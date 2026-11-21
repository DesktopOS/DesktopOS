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
  return {static_cast<int32_t>(x), static_cast<int32_t>(y), width, height};
}

Rectangle Floating::hold(int64_t x, int64_t y, int64_t width, int64_t height) const {
  auto wide = static_cast<int64_t>(width_);
  auto high = static_cast<int64_t>(height_);
  width = std::clamp<int64_t>(width, std::min<int64_t>(Frame::kMinimumWidth, wide), wide);
  height = std::clamp<int64_t>(height, std::min<int64_t>(Frame::kMinimumHeight, high), high);
  x = std::clamp<int64_t>(x, 0, wide - width);
  y = std::clamp<int64_t>(y, 0, high - height);
  return {static_cast<int32_t>(x), static_cast<int32_t>(y), static_cast<uint32_t>(width),
          static_cast<uint32_t>(height)};
}

Rectangle Floating::reach(int64_t x, int64_t y, int64_t width, int64_t height) const {
  auto held = hold(0, 0, width, height);
  auto wide = static_cast<int64_t>(held.width);
  auto high = static_cast<int64_t>(held.height);

  // Across, kReach of it inside, or all of it if it is narrower. Down, its top border and caption
  // inside, and never above the top, where the panel would cover the caption.
  auto across = std::min<int64_t>(kReach, wide);
  auto down = std::min<int64_t>(Frame::kRing * Frame::kRings + Frame::kCaptionHeight, high);
  x = std::clamp<int64_t>(x, across - wide, static_cast<int64_t>(width_) - across);
  y = std::clamp<int64_t>(y, 0, static_cast<int64_t>(height_) - down);
  return {static_cast<int32_t>(x), static_cast<int32_t>(y), held.width, held.height};
}

Floating::Inside Floating::inside(const Rectangle &area) const {
  return {area.x >= 0 && area.right() <= static_cast<int64_t>(width_),
          area.y >= 0 && area.bottom() <= static_cast<int64_t>(height_)};
}

Rectangle Floating::keep(Inside before, const Rectangle &area) const {
  auto held = hold(area.x, area.y, area.width, area.height);
  auto reached = reach(area.x, area.y, area.width, area.height);
  return {before.across ? held.x : reached.x, before.down ? held.y : reached.y, held.width,
          held.height};
}

void Floating::resize(uint32_t width, uint32_t height) {
  // Inside is judged against the area the windows were held in, before it changes.
  std::vector<Inside> before;
  before.reserve(windows_.size());
  for (const auto &entry : windows_) {
    before.push_back(inside(entry.area));
  }
  width_ = width;
  height_ = height;
  for (size_t index = 0; index < windows_.size(); ++index) {
    auto &area = windows_[index].area;
    area = keep(before[index], area);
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
    entry->area = keep(inside(entry->area), area);
  }
}

void Floating::move(uint32_t window, int32_t x, int32_t y) {
  if (auto *entry = find(window)) {
    entry->area = reach(x, y, entry->area.width, entry->area.height);
  }
}

void Floating::stretch(uint32_t window, Part grip, int32_t x, int32_t y) {
  auto *entry = find(window);
  if (entry == nullptr || !resizes(grip)) {
    return;
  }

  // Each moving edge stops short of the minimum size against the edge opposite, at the edge of the
  // area, and where the window would be larger than the area, so the opposite edge never moves,
  // though it may be past the area's edge.
  int64_t left = entry->area.x;
  int64_t top = entry->area.y;
  int64_t right = entry->area.right();
  int64_t bottom = entry->area.bottom();
  int64_t narrowest = Frame::kMinimumWidth;
  int64_t shortest = Frame::kMinimumHeight;
  int64_t wide = width_;
  int64_t high = height_;

  if (movesLeftEdge(grip)) {
    auto low = std::max<int64_t>(0, right - wide);
    left = std::clamp<int64_t>(x, low, std::max(low, right - narrowest));
  } else if (movesRightEdge(grip)) {
    auto most = std::min(wide, left + wide);
    right = std::clamp<int64_t>(x, std::min(left + narrowest, most), most);
  }
  if (movesTopEdge(grip)) {
    auto low = std::max<int64_t>(0, bottom - high);
    top = std::clamp<int64_t>(y, low, std::max(low, bottom - shortest));
  } else if (movesBottomEdge(grip)) {
    auto most = std::min(high, top + high);
    bottom = std::clamp<int64_t>(y, std::min(top + shortest, most), most);
  }

  entry->area = reach(left, top, right - left, bottom - top);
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
