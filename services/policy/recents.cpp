/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recent documents
 *   Desktop Policy Service
 **********************************************************/
#include "recents.h"

#include <algorithm>
#include <filesystem/view.h>
#include <iterator>
#include <utility>

namespace desktop::policy {
bool Recents::load(const settings::Value &value) {
  recents_.clear();
  const auto *list = value.isObject() ? value.find("recent") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }

  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    const auto *application = entry.find("application");
    const auto *path = entry.find("path");
    const auto *write = entry.find("write");
    const auto *used = entry.find("used");
    if (!application || !application->isString() || application->asString().empty() || !path ||
        !path->isString() || !filesystem::view::checkPath(path->asString()) || !write ||
        !write->isBoolean() || !used || !used->isInteger()) {
      continue;
    }
    add(application->asString(), path->asString(), write->asBoolean(), used->asInteger());
  }
  return true;
}

settings::Value Recents::save() const {
  settings::Value::Array list;
  for (const auto &recent : recents_) {
    list.emplace_back(settings::Value::Object{
        {"application", settings::Value(recent.application)},
        {"path", settings::Value(recent.path)},
        {"write", settings::Value(recent.write)},
        {"used", settings::Value(recent.used)},
    });
  }
  return settings::Value(settings::Value::Object{{"recent", settings::Value(std::move(list))}});
}

void Recents::add(std::string application, std::string path, bool write, int64_t now) {
  for (auto &recent : recents_) {
    if ((recent.application == application) && filesystem::view::same(recent.path, path)) {
      recent.write = recent.write || write;
      recent.used = std::max(recent.used, now);
      return;
    }
  }

  // Room for one more of this application's, made by dropping what it was given longest ago.
  auto held = std::ranges::count_if(
      recents_, [&](const Recent &recent) { return recent.application == application; });
  if (static_cast<size_t>(held) >= kPerApplication) {
    auto oldest = recents_.end();
    for (auto at = recents_.begin(); at != recents_.end(); ++at) {
      if ((at->application == application) &&
          ((oldest == recents_.end()) || (at->used < oldest->used))) {
        oldest = at;
      }
    }
    if (oldest->used > now) {
      return;
    }
    recents_.erase(oldest);
  }
  recents_.push_back({std::move(application), std::move(path), write, now});
}

bool Recents::forget(std::string_view application, std::string_view path) {
  return std::erase_if(recents_, [&](const Recent &recent) {
           return (recent.application == application) &&
                  (path.empty() || filesystem::view::same(recent.path, path));
         }) != 0;
}

std::vector<Recent> Recents::of(std::string_view application) const {
  std::vector<Recent> found;
  std::ranges::copy_if(recents_, std::back_inserter(found),
                       [&](const Recent &recent) { return recent.application == application; });
  std::ranges::stable_sort(
      found, [](const Recent &first, const Recent &second) { return first.used > second.used; });
  return found;
}
} // namespace desktop::policy
