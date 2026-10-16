/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The installed icon sets, for tests on the build machine
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <drawing/icons.h>
#include <icons/cursors.h>
#include <icons/window.h>

#include <map>
#include <memory>
#include <optional>
#include <stdio.h>
#include <string>
#include <vector>

namespace desktop::compositor::testing {

// A set as the build compiled it, read out of ICON_DIRECTORY, which the build sets. A frame or an
// arrow checked against pictures nobody ships would be checked against nothing. Opened once and
// kept for the life of the test. Null, and said, when it cannot be read.
inline const drawing::Icons *installedIcons(std::string_view set) {
  static std::map<std::string, std::unique_ptr<drawing::Icons>, std::less<>> opened;
  if (auto found = opened.find(set); found != opened.end()) {
    return found->second.get();
  }

  std::string path = ICON_DIRECTORY;
  path.append(set);
  path.append(".icons");

  std::vector<uint8_t> bytes;
  if (auto *file = fopen(path.c_str(), "rb")) {
    uint8_t block[4096];
    for (size_t took = fread(block, 1, sizeof(block), file); took != 0;
         took = fread(block, 1, sizeof(block), file)) {
      bytes.insert(bytes.end(), block, block + took);
    }
    fclose(file);
  }

  auto icons = drawing::Icons::copy(bytes);
  if (!icons) {
    printf("%s could not be read\n", path.c_str());
  }
  return opened.emplace(std::string(set), std::move(icons)).first->second.get();
}

inline const drawing::Icons *windowIcons() { return installedIcons(icons::window::kSet); }
inline const drawing::Icons *cursorIcons() { return installedIcons(icons::cursors::kSet); }

// A cursor from that set, as the Screen builds it, or nothing when it cannot be read.
inline std::optional<Scene::Cursor> cursor(std::string_view name) {
  auto *set = cursorIcons();
  auto icon = set ? set->find(name) : std::nullopt;
  return icon ? std::optional(Scene::Cursor(std::move(*icon))) : std::nullopt;
}
inline std::optional<Scene::Cursor> arrow() { return cursor(icons::cursors::kArrow); }
} // namespace desktop::compositor::testing
