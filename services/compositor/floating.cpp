/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows placed by hand
 *   Desktop Core Program
 **********************************************************/
#include "floating.h"
#include <algorithm>

namespace desktop::compositor {

Floating::Entry *Floating::find(uint32_t window) {
  for (auto &entry : windows_) {
    if (entry.window == window) {
      return &entry;
    }
  }
  return nullptr;
}

const Floating::Entry *Floating::find(uint32_t window) const {
  return const_cast<Floating *>(this)->find(window);
}

Rectangle besideArea(const Rectangle &parent, uint32_t width, uint32_t height, uint32_t areaWidth,
                     uint32_t areaHeight, uint32_t gap) {
  width = std::min(width, areaWidth);
  height = std::min(height, areaHeight);
  auto right = static_cast<int64_t>(parent.x) + parent.width + gap;
  auto left = static_cast<int64_t>(parent.x) - gap - width;
  int64_t x = 0;
  if (right + width <= areaWidth) {
    x = right;
  } else if (left >= 0) {
    x = left;
  } else if (static_cast<int64_t>(areaWidth) - (static_cast<int64_t>(parent.x) + parent.width) >=
             static_cast<int64_t>(parent.x)) {
    x = static_cast<int64_t>(areaWidth) - width;
  }
  auto y = static_cast<int64_t>(parent.y) + (static_cast<int64_t>(parent.height) - height) / 2;
  y = std::clamp<int64_t>(y, 0, static_cast<int64_t>(areaHeight) - height);
  return {static_cast<uint32_t>(x), static_cast<uint32_t>(y), width, height};
}

Rectangle Floating::hold(int64_t x, int64_t y, int64_t width, int64_t height) const {
  auto wide = static_cast<int64_t>(width_);
  auto high = static_cast<int64_t>(height_);
  width = std::clamp<int64_t>(width, std::min<int64_t>(Frame::kMinimumWidth, wide), wide);
  height = std::clamp<int64_t>(height, std::min<int64_t>(Frame::kMinimumHeight, high), high);
  x = std::clamp<int64_t>(x, 0, wide - width);
  y = std::clamp<int64_t>(y, 0, high - height);
  return {static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(width),
          static_cast<uint32_t>(height)};
}

void Floating::resize(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;
  for (auto &entry : windows_) {
    const auto &area = entry.area;
    entry.area = hold(area.x, area.y, area.width, area.height);
  }
}

void Floating::add(uint32_t window, const Rectangle &area) {
  if (window == 0 || holds(window)) {
    return;
  }
  windows_.push_back({window, hold(area.x, area.y, area.width, area.height)});
}

void Floating::remove(uint32_t window) {
  std::erase_if(windows_, [window](const Entry &entry) { return entry.window == window; });
}

bool Floating::holds(uint32_t window) const { return find(window) != nullptr; }

Rectangle Floating::areaOf(uint32_t window) const {
  const auto *entry = find(window);
  return entry ? entry->area : Rectangle{};
}

bool Floating::raise(uint32_t window) {
  auto found = std::ranges::find_if(
      windows_, [window](const Entry &entry) { return entry.window == window; });
  if (found == windows_.end() || found + 1 == windows_.end()) {
    return false;
  }

  // Rotated, so the windows it passes keep their order among themselves.
  std::rotate(found, found + 1, windows_.end());
  return true;
}

void Floating::reshape(uint32_t window, const Rectangle &area) {
  if (auto *entry = find(window)) {
    entry->area = hold(area.x, area.y, area.width, area.height);
  }
}

void Floating::move(uint32_t window, int32_t x, int32_t y) {
  if (auto *entry = find(window)) {
    entry->area = hold(x, y, entry->area.width, entry->area.height);
  }
}

void Floating::stretch(uint32_t window, Part grip, int32_t x, int32_t y) {
  auto *entry = find(window);
  if (entry == nullptr || !resizes(grip)) {
    return;
  }

  // Each moving edge stops short of the minimum size against the edge opposite, and at the edge of
  // the area, so the opposite edge never moves.
  int64_t left = entry->area.x;
  int64_t top = entry->area.y;
  int64_t right = entry->area.right();
  int64_t bottom = entry->area.bottom();
  int64_t wide = Frame::kMinimumWidth;
  int64_t high = Frame::kMinimumHeight;

  if (movesLeftEdge(grip)) {
    left = std::clamp<int64_t>(x, 0, std::max<int64_t>(0, right - wide));
  } else if (movesRightEdge(grip)) {
    right = std::clamp<int64_t>(x, std::min<int64_t>(left + wide, width_), width_);
  }
  if (movesTopEdge(grip)) {
    top = std::clamp<int64_t>(y, 0, std::max<int64_t>(0, bottom - high));
  } else if (movesBottomEdge(grip)) {
    bottom = std::clamp<int64_t>(y, std::min<int64_t>(top + high, height_), height_);
  }

  entry->area = hold(left, top, right - left, bottom - top);
}

std::vector<uint32_t> Floating::order() const {
  std::vector<uint32_t> order;
  order.reserve(windows_.size());
  for (const auto &entry : windows_) {
    order.push_back(entry.window);
  }
  return order;
}
} // namespace desktop::compositor
