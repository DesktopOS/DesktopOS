/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window geometry
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <cstdint>

// The arithmetic both ends of services/compositor/window.capnp do, in the one place, so that a
// client and the compositor cannot round a size differently and disagree about how large a buffer
// is. Nothing here reaches a channel or a system call, which is what lets the compositor's own
// tests run on the build machine.
namespace desktop::window {

// A scale of 120 is 1.0, 180 is 1.5, 240 is 2.0. A fraction because a screen is whatever density
// it is; 120ths rather than a float because both ends multiply by it and have to reach the same
// integer, and 120 divides every scale anybody ships. See services/windows.md.
inline constexpr uint32_t kUnitScale = 120;

// How many pixels a logical extent is, rounded up: a window that came out half a pixel short would
// leave a line of the screen nobody drew.
constexpr uint32_t pixelsFor(uint32_t logical, uint32_t scale) {
  return static_cast<uint32_t>((static_cast<uint64_t>(logical) * scale + kUnitScale - 1) /
                               kUnitScale);
}

// And back, rounded down, so that a logical size always fits in the pixels it came from. What is
// left over belongs to the compositor rather than to the window.
constexpr uint32_t logicalFor(uint32_t pixels, uint32_t scale) {
  return scale == 0 ? 0
                    : static_cast<uint32_t>((static_cast<uint64_t>(pixels) * kUnitScale) / scale);
}

// A rectangle. Which space it is in is the caller's to know: a window's damage is in its own
// buffer's pixels, the compositor's scene is in the output's, and a layout is in logical units.
// Nothing here converts, which is what keeps the three from being taken for one another.
struct Rectangle {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;

  constexpr bool operator==(const Rectangle &) const = default;

  constexpr bool empty() const { return width == 0 || height == 0; }
  constexpr uint32_t right() const { return x + width; }
  constexpr uint32_t bottom() const { return y + height; }

  // The part of this that is also in `other`, which is empty when they do not meet.
  constexpr Rectangle meet(const Rectangle &other) const {
    auto left = x > other.x ? x : other.x;
    auto top = y > other.y ? y : other.y;
    auto edge = right() < other.right() ? right() : other.right();
    auto foot = bottom() < other.bottom() ? bottom() : other.bottom();

    if (left >= edge || top >= foot) {
      return {};
    }

    return {left, top, edge - left, foot - top};
  }

  // The smallest rectangle holding both. An empty operand contributes nothing.
  constexpr Rectangle join(const Rectangle &other) const {
    if (empty()) {
      return other;
    }
    if (other.empty()) {
      return *this;
    }

    auto left = x < other.x ? x : other.x;
    auto top = y < other.y ? y : other.y;
    auto edge = right() > other.right() ? right() : other.right();
    auto foot = bottom() > other.bottom() ? bottom() : other.bottom();

    return {left, top, edge - left, foot - top};
  }

  constexpr bool holds(const Rectangle &other) const {
    return !other.empty() && other.x >= x && other.y >= y && other.right() <= right() &&
           other.bottom() <= bottom();
  }
};
} // namespace desktop::window
