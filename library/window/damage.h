/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Damage a GPU-drawn frame reports
 *   Desktop Libraries
 **********************************************************/
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <window/surface.h>

namespace desktop::window {

// What desktop_window_surface_commit sends as a commit's damage: each rectangle clipped to the
// `width` by `height` buffer, empty ones left out; all of the buffer when none is given, or when
// clipping leaves none, since a present that names no change still replaces the buffer; and the one
// rectangle bounding them all past DESKTOP_WINDOW_MOST_DAMAGE.
struct DamageRectangle {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
};

inline std::vector<DamageRectangle> clippedDamage(const desktop_window_rectangle *damage,
                                                  size_t count, uint32_t width, uint32_t height) {
  std::vector<DamageRectangle> clipped;
  for (size_t index = 0; index < count; ++index) {
    const auto &given = damage[index];
    auto left = std::clamp<int64_t>(given.x, 0, width);
    auto top = std::clamp<int64_t>(given.y, 0, height);
    auto right = std::clamp<int64_t>(int64_t{given.x} + given.width, 0, width);
    auto bottom = std::clamp<int64_t>(int64_t{given.y} + given.height, 0, height);
    if ((right > left) && (bottom > top)) {
      clipped.push_back({static_cast<uint32_t>(left), static_cast<uint32_t>(top),
                         static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)});
    }
  }

  if (clipped.empty()) {
    return {{0, 0, width, height}};
  }

  if (clipped.size() > DESKTOP_WINDOW_MOST_DAMAGE) {
    auto bounds = clipped.front();
    auto right = bounds.x + bounds.width;
    auto bottom = bounds.y + bounds.height;
    for (const auto &each : clipped) {
      bounds.x = std::min(bounds.x, each.x);
      bounds.y = std::min(bounds.y, each.y);
      right = std::max(right, each.x + each.width);
      bottom = std::max(bottom, each.y + each.height);
    }
    bounds.width = right - bounds.x;
    bounds.height = bottom - bounds.y;
    return {bounds};
  }
  return clipped;
}
} // namespace desktop::window
