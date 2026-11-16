/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Folders chosen for applications
 *   Desktop Policy Service
 **********************************************************/
#include "folders.h"

#include <algorithm>
#include <filesystem/view.h>
#include <iterator>
#include <utility>

namespace desktop::policy {
bool Folders::load(const settings::Value &value) {
  folders_.clear();
  const auto *list = value.isObject() ? value.find("folders") : nullptr;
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
    if (!application || !application->isString() || application->asString().empty() || !path ||
        !path->isString() || !filesystem::view::checkPath(path->asString()) || !write ||
        !write->isBoolean()) {
      continue;
    }
    (void)add(application->asString(), path->asString(), write->asBoolean());
  }
  return true;
}

settings::Value Folders::save() const {
  settings::Value::Array list;
  for (const auto &folder : folders_) {
    list.emplace_back(settings::Value::Object{
        {"application", settings::Value(folder.application)},
        {"path", settings::Value(folder.path)},
        {"write", settings::Value(folder.write)},
    });
  }
  return settings::Value(settings::Value::Object{{"folders", settings::Value(std::move(list))}});
}

bool Folders::add(std::string application, std::string path, bool write) {
  for (auto &folder : folders_) {
    if ((folder.application == application) && filesystem::view::same(folder.path, path)) {
      folder.write = folder.write || write;
      return true;
    }
  }
  auto held = std::ranges::count_if(
      folders_, [&](const Folder &folder) { return folder.application == application; });
  if (static_cast<size_t>(held) >= kPerApplication) {
    return false;
  }
  folders_.push_back({std::move(application), std::move(path), write});
  return true;
}

bool Folders::forget(std::string_view application, std::string_view path) {
  return std::erase_if(folders_, [&](const Folder &folder) {
           return (folder.application == application) && filesystem::view::same(folder.path, path);
         }) != 0;
}

std::vector<Folder> Folders::of(std::string_view application) const {
  std::vector<Folder> found;
  std::ranges::copy_if(folders_, std::back_inserter(found),
                       [&](const Folder &folder) { return folder.application == application; });
  return found;
}
} // namespace desktop::policy
