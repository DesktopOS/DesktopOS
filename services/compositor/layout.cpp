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
}

void Layout::add(uint32_t window) {
  if (holds(window)) {
    return;
  }

  windows_.push_back(window);
}

void Layout::remove(uint32_t window) {
  windows_.erase(std::remove(windows_.begin(), windows_.end(), window), windows_.end());
}

bool Layout::holds(uint32_t window) const {
  return std::find(windows_.begin(), windows_.end(), window) != windows_.end();
}

Rectangle Layout::areaOf(uint32_t window) const {
  if (!holds(window) || width_ == 0 || height_ == 0) {
    return {};
  }

  return {0, 0, width_, height_};
}
} // namespace desktop::compositor
