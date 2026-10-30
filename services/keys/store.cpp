/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the key agent keeps
 *   Desktop Key Agent
 **********************************************************/
#include "store.h"

#include <algorithm>
#include <filesystem/name.h>
#include <utility>

namespace desktop::keys {
namespace {

constexpr size_t kLongestName = 64;

bool nameCharacter(char character) {
  return ((character >= 'a') && (character <= 'z')) || ((character >= 'A') && (character <= 'Z')) ||
         ((character >= '0') && (character <= '9')) || (character == '.') || (character == '_') ||
         (character == '-') || (character == '+') || (character == '@');
}

bool taken(const std::vector<std::string> &names, std::string_view name) {
  return std::ranges::any_of(
      names, [&](const std::string &held) { return filesystem::sameName(held, name); });
}
} // namespace

bool checkName(std::string_view name) {
  return !name.empty() && (name.size() <= kLongestName) && (name.front() != '.') &&
         (name.front() != '-') && std::ranges::all_of(name, nameCharacter);
}

std::string nameFor(std::string_view comment, const std::vector<std::string> &names) {
  std::string base;
  if (checkName(comment)) {
    base = comment;
  } else {
    // ssh-add sends a key file's path when the key has no comment of its own.
    auto slash = comment.find_last_of('/');
    auto leaf = (slash == std::string_view::npos) ? comment : comment.substr(slash + 1);
    for (auto character : leaf) {
      base += nameCharacter(character) ? character : '-';
    }
    while (!base.empty() && ((base.front() == '.') || (base.front() == '-'))) {
      base.erase(base.begin());
    }
    base.resize(std::min(base.size(), kLongestName - 4));
    if (base.empty()) {
      base = "key";
    }
  }
  base.resize(std::min(base.size(), kLongestName - 4));

  auto name = base;
  for (unsigned suffix = 2; taken(names, name); ++suffix) {
    name = base + "-" + std::to_string(suffix);
  }
  return name;
}

bool Store::load(const settings::Value &value) {
  keys_.clear();
  const auto *list = value.isObject() ? value.find("ssh") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }
  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    const auto *name = entry.find("name");
    const auto *secret = entry.find("secret");
    const auto *added = entry.find("added");
    const auto *expires = entry.find("expires");
    const auto *confirm = entry.find("confirm");
    if (!name || !name->isString() || !checkName(name->asString()) || !secret ||
        !secret->isString() || secret->asString().empty() || find(name->asString())) {
      continue;
    }
    KeptKey key{name->asString(), secret->asString()};
    key.added = (added && added->isInteger()) ? added->asInteger() : 0;
    key.expires = (expires && expires->isInteger()) ? expires->asInteger() : 0;
    key.confirm = confirm && confirm->isBoolean() && confirm->asBoolean();
    keys_.push_back(std::move(key));
  }
  return true;
}

settings::Value Store::save() const {
  settings::Value::Array list;
  for (const auto &key : keys_) {
    settings::Value::Object entry{
        {"name", settings::Value(key.name)},
        {"secret", settings::Value(key.secret)},
        {"added", settings::Value(key.added)},
    };
    if (key.expires) {
      entry.emplace_back("expires", settings::Value(key.expires));
    }
    if (key.confirm) {
      entry.emplace_back("confirm", settings::Value(true));
    }
    list.emplace_back(std::move(entry));
  }
  return settings::Value(settings::Value::Object{{"ssh", settings::Value(std::move(list))}});
}

std::vector<std::string> Store::names() const {
  std::vector<std::string> names;
  for (const auto &key : keys_) {
    names.push_back(key.name);
  }
  return names;
}

const KeptKey *Store::find(std::string_view name) const {
  auto found = std::ranges::find_if(
      keys_, [&](const KeptKey &key) { return filesystem::sameName(key.name, name); });
  return (found == keys_.end()) ? nullptr : &*found;
}

bool Store::keep(KeptKey key) {
  if (!checkName(key.name)) {
    return false;
  }
  for (auto &held : keys_) {
    if (filesystem::sameName(held.name, key.name)) {
      held = std::move(key);
      return true;
    }
  }
  keys_.push_back(std::move(key));
  std::ranges::sort(keys_, [](const KeptKey &first, const KeptKey &second) {
    return filesystem::compareNames(first.name, second.name) < 0;
  });
  return true;
}

bool Store::remove(std::string_view name) {
  return std::erase_if(
             keys_, [&](const KeptKey &key) { return filesystem::sameName(key.name, name); }) != 0;
}

bool Store::rename(std::string_view name, std::string_view to) {
  auto *key = const_cast<KeptKey *>(find(name));
  const auto *other = find(to);
  if (!key || !checkName(to) || (other && (other != key))) {
    return false;
  }
  auto renamed = *key;
  renamed.name = to;
  remove(std::string(name));
  return keep(std::move(renamed));
}

bool Store::expire(int64_t now) {
  return std::erase_if(
             keys_, [&](const KeptKey &key) { return key.expires && (key.expires <= now); }) != 0;
}
} // namespace desktop::keys
