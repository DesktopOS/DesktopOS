/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#include "layout.h"
#include <algorithm>

namespace desktop::compositor {

void Layout::resize(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;

  // The ones filling the screen follow it without being asked. The ones that are not are held
  // inside the new screen, which is what stops a window vanishing off a display that shrank.
  for (auto &placed : windows_) {
    if (!placed.maximized && !placed.area.empty()) {
      placed.area = allow(placed.area);
    }
  }
}

const Layout::Placed *Layout::find(uint32_t window) const {
  for (const auto &placed : windows_) {
    if (placed.window == window) {
      return &placed;
    }
  }

  return nullptr;
}

Layout::Placed *Layout::find(uint32_t window) {
  return const_cast<Placed *>(static_cast<const Layout *>(this)->find(window));
}

void Layout::add(uint32_t window) {
  if (holds(window)) {
    return;
  }

  windows_.push_back(Placed{window, {}, true});
}

void Layout::remove(uint32_t window) {
  windows_.erase(std::remove_if(windows_.begin(), windows_.end(),
                                [window](const Placed &placed) { return placed.window == window; }),
                 windows_.end());
}

bool Layout::holds(uint32_t window) const { return find(window) != nullptr; }

std::vector<uint32_t> Layout::order() const {
  std::vector<uint32_t> order;
  order.reserve(windows_.size());

  for (const auto &placed : windows_) {
    order.push_back(placed.window);
  }

  return order;
}

Rectangle Layout::allow(const Rectangle &area) const {
  if (width_ == 0 || height_ == 0) {
    return {};
  }

  auto width = area.width < Frame::kMinimumWidth ? Frame::kMinimumWidth : area.width;
  auto height = area.height < Frame::kMinimumHeight ? Frame::kMinimumHeight : area.height;
  width = width > width_ ? width_ : width;
  height = height > height_ ? height_ : height;

  // Held inside the screen rather than merely clipped by it: a window whose caption was off the top
  // is a window nobody can take hold of again.
  auto x = area.x + width > width_ ? width_ - width : area.x;
  auto y = area.y + height > height_ ? height_ - height : area.y;

  return {x, y, width, height};
}

void Layout::place(uint32_t window, const Rectangle &area) {
  auto *placed = find(window);
  if (placed == nullptr) {
    return;
  }

  auto within = allow(area);
  if (within.empty()) {
    return;
  }

  placed->area = within;
  placed->maximized = false;
}

void Layout::maximize(uint32_t window, bool maximized) {
  auto *placed = find(window);
  if (placed == nullptr || placed->maximized == maximized) {
    return;
  }

  // Restoring a window nobody ever moved gives it something rather than nothing: three quarters of
  // the screen, centred, which is a shape somebody can then drag.
  if (!maximized && placed->area.empty()) {
    auto width = width_ - width_ / 4;
    auto height = height_ - height_ / 4;
    placed->area = allow({(width_ - width) / 2, (height_ - height) / 2, width, height});
  }

  placed->maximized = maximized;
}

bool Layout::maximized(uint32_t window) const {
  const auto *placed = find(window);
  return placed != nullptr && placed->maximized;
}

Rectangle Layout::areaOf(uint32_t window) const {
  const auto *placed = find(window);
  if (placed == nullptr || width_ == 0 || height_ == 0) {
    return {};
  }

  if (placed->maximized || placed->area.empty()) {
    return {0, 0, width_, height_};
  }

  return placed->area;
}
} // namespace desktop::compositor
