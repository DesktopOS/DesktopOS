/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Drawing a screenshot's selection
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <window/geometry.h>

namespace desktop::compositor {

// The rectangle a person draws with the pointer to say what a screenshot shows (see
// services/windows.md, Screenshots): from the pixel pressed to the one the pointer has reached,
// both included, on the output it was pressed on.
//
// Pure policy, like Idle: positions are the output's own pixels, and the caller says which output
// the press was on and how large that is.
class Selection {
public:
  // A press at `x`, `y` of `output`, `width` by `height` pixels. Nothing is selected until it
  // moves.
  void press(uint32_t output, uint32_t width, uint32_t height, int32_t x, int32_t y) {
    output_ = output;
    width_ = width;
    height_ = height;
    pressed_ = width && height;
    fromX_ = toX_ = held(x, width);
    fromY_ = toY_ = held(y, height);
  }

  // The pointer reached `x`, `y`, which may be past the output's edges, where the rectangle stops.
  // Whether that changed what is selected.
  bool move(int32_t x, int32_t y) {
    if (!pressed_) {
      return false;
    }
    x = held(x, width_);
    y = held(y, height_);
    if (x == toX_ && y == toY_) {
      return false;
    }
    toX_ = x;
    toY_ = y;
    return true;
  }

  // Whether a press has started the rectangle, and on which output.
  bool pressed() const { return pressed_; }
  uint32_t output() const { return output_; }

  // What is selected, empty before a press and while the pointer is where it was pressed, as it is
  // for a click, which selects nothing.
  window::Rectangle area() const {
    if (!pressed_ || (fromX_ == toX_ && fromY_ == toY_)) {
      return {};
    }
    return {std::min(fromX_, toX_), std::min(fromY_, toY_),
            static_cast<uint32_t>(std::abs(toX_ - fromX_)) + 1,
            static_cast<uint32_t>(std::abs(toY_ - fromY_)) + 1};
  }

private:
  static int32_t held(int32_t at, uint32_t size) {
    return std::clamp(at, 0, std::max(static_cast<int32_t>(size), 1) - 1);
  }

  bool pressed_ = false;
  uint32_t output_ = 0;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  int32_t fromX_ = 0;
  int32_t fromY_ = 0;
  int32_t toX_ = 0;
  int32_t toY_ = 0;
};
} // namespace desktop::compositor
