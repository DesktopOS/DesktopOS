/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window geometry
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <cstdint>

// Size arithmetic shared by both ends of services/compositor/window.capnp, so a client and the
// compositor cannot round differently and disagree about a buffer's size. Nothing here uses
// channels or system calls, so the compositor's tests can run on the build machine.
namespace desktop::window {

// A scale of 120 is 1.0, 180 is 1.5, 240 is 2.0. Integer 120ths rather than a float so both ends
// compute the same integers; 120 divides every common scale. See services/windows.md.
inline constexpr uint32_t kUnitScale = 120;

// Pixels for a logical extent, rounded up: a window half a pixel short would leave an undrawn line.
constexpr uint32_t pixelsFor(uint32_t logical, uint32_t scale) {
  return static_cast<uint32_t>((static_cast<uint64_t>(logical) * scale + kUnitScale - 1) /
                               kUnitScale);
}

// Logical units for a pixel extent, rounded down, so a logical size always fits in its pixels. The
// remainder belongs to the compositor.
constexpr uint32_t logicalFor(uint32_t pixels, uint32_t scale) {
  return scale == 0 ? 0
                    : static_cast<uint32_t>((static_cast<uint64_t>(pixels) * kUnitScale) / scale);
}

// A rectangle. The caller tracks which space it is in: a window's damage is in its buffer's pixels,
// the compositor's scene in the output's, and layout in logical units. Nothing here converts
// between them.
struct Rectangle {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;

  constexpr bool operator==(const Rectangle &) const = default;

  constexpr bool empty() const { return width == 0 || height == 0; }
  constexpr uint32_t right() const { return x + width; }
  constexpr uint32_t bottom() const { return y + height; }

  // The intersection with `other`, empty if they do not overlap.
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

  // The smallest rectangle containing both. Empty operands contribute nothing.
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
