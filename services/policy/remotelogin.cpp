/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Who may log in from another computer
 *   Desktop Policy Service
 **********************************************************/
#include "remotelogin.h"

#include "../ssh/publickey.h"

#include <algorithm>
#include <filesystem/name.h>
#include <utility>

namespace desktop::policy {
namespace {

std::string textIn(const settings::Value &entry, std::string_view name) {
  const auto *value = entry.find(name);
  return (value && value->isString()) ? value->asString() : std::string();
}

int64_t timeIn(const settings::Value &entry, std::string_view name) {
  const auto *value = entry.find(name);
  return (value && value->isNumber()) ? static_cast<int64_t>(value->asNumber()) : 0;
}

bool trueIn(const settings::Value &entry, std::string_view name) {
  const auto *value = entry.find(name);
  return value && value->isBoolean() && value->asBoolean();
}
} // namespace

bool RemoteLogin::load(const settings::Value &value) {
  enabled = false;
  tunnels = false;
  keys_.clear();
  const auto *list = value.isObject() ? value.find("keys") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }
  enabled = trueIn(value, "enabled");
  tunnels = trueIn(value, "tunnels");
  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    RemoteKey key;
    std::string problem;
    auto read = ssh::readPublicKey(textIn(entry, "key"), problem);
    if (!read) {
      continue;
    }
    key.key = read->text();
    key.name = textIn(entry, "name");
    key.profile = textIn(entry, "profile");
    key.run = trueIn(entry, "run");
    key.added = timeIn(entry, "added");
    key.used = timeIn(entry, "used");
    key.from = textIn(entry, "from");
    if (!find(key.key)) {
      (void)keep(std::move(key));
    }
  }
  return true;
}

settings::Value RemoteLogin::save() const {
  settings::Value::Array list;
  for (const auto &key : keys_) {
    list.emplace_back(settings::Value::Object{
        {"key", settings::Value(key.key)},
        {"name", settings::Value(key.name)},
        {"profile", settings::Value(key.profile)},
        {"run", settings::Value(key.run)},
        {"added", settings::Value(static_cast<double>(key.added))},
        {"used", settings::Value(static_cast<double>(key.used))},
        {"from", settings::Value(key.from)},
    });
  }
  return settings::Value(settings::Value::Object{
      {"enabled", settings::Value(enabled)},
      {"tunnels", settings::Value(tunnels)},
      {"keys", settings::Value(std::move(list))},
  });
}

const RemoteKey *RemoteLogin::find(std::string_view key) const {
  auto found = std::ranges::find(keys_, key, &RemoteKey::key);
  return (found == keys_.end()) ? nullptr : &*found;
}

bool RemoteLogin::usableName(std::string_view name) {
  return !name.empty() && (name.size() <= kLongestName) && (name.front() != ' ') &&
         (name.back() != ' ') && std::ranges::none_of(name, [](unsigned char character) {
           return (character < 0x20) || (character == 0x7f);
         });
}

bool RemoteLogin::keep(RemoteKey key) {
  if (key.key.empty() || key.profile.empty() || !usableName(key.name)) {
    return false;
  }
  auto found = std::ranges::find(keys_, key.key, &RemoteKey::key);
  if (found != keys_.end()) {
    key.added = found->added;
    key.used = found->used;
    key.from = found->from;
    *found = std::move(key);
    return true;
  }
  if (keys_.size() >= kMostKeys) {
    return false;
  }
  keys_.push_back(std::move(key));
  return true;
}

bool RemoteLogin::remove(std::string_view key) {
  return std::erase_if(keys_, [&](const RemoteKey &held) { return held.key == key; }) != 0;
}

bool RemoteLogin::used(std::string_view key, std::string address, int64_t now) {
  auto found = std::ranges::find(keys_, key, &RemoteKey::key);
  if (found == keys_.end()) {
    return false;
  }
  found->used = now;
  found->from = std::move(address);
  return true;
}

bool RemoteLogin::widens(const RemoteKey &key, std::string_view everything) const {
  const auto *held = find(key.key);
  if (!held || (key.run && !held->run)) {
    return true;
  }
  return !filesystem::sameName(key.profile, held->profile) &&
         !filesystem::sameName(held->profile, everything);
}
} // namespace desktop::policy
