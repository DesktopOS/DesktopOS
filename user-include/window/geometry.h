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

// Pixels for a font's em of `logical` units: exact rather than rounded, since text is drawn at
// fractional sizes, and rounding up would make each size a different fraction larger than asked.
constexpr float emPixels(uint32_t logical, uint32_t scale) {
  return static_cast<float>(logical) * static_cast<float>(scale) / static_cast<float>(kUnitScale);
}

// Pixels for a logical position, rounded up as pixelsFor is on either side of zero, so a window's
// edges keep their order however far it is past the left or top of the screen.
constexpr int32_t pixelsAt(int32_t logical, uint32_t scale) {
  auto product = static_cast<int64_t>(logical) * scale;
  return static_cast<int32_t>(product >= 0 ? (product + kUnitScale - 1) / kUnitScale
                                           : product / static_cast<int64_t>(kUnitScale));
}

// Logical units for a pixel extent, rounded down, so a logical size always fits in its pixels. The
// remainder belongs to the compositor.
constexpr uint32_t logicalFor(uint32_t pixels, uint32_t scale) {
  return scale == 0 ? 0
                    : static_cast<uint32_t>((static_cast<uint64_t>(pixels) * kUnitScale) / scale);
}

// Logical units for a pixel extent, rounded up, so the logical size's pixels cover it: for what
// must reach the far edge of an output, as the panel does, at the cost of up to a unit past it.
constexpr uint32_t logicalCovering(uint32_t pixels, uint32_t scale) {
  return scale == 0 ? 0
                    : static_cast<uint32_t>(
                          (static_cast<uint64_t>(pixels) * kUnitScale + scale - 1) / scale);
}

// Logical units for a pixel position, rounded down as logicalFor is on either side of zero.
constexpr int32_t logicalAt(int32_t pixels, uint32_t scale) {
  if (scale == 0) {
    return 0;
  }
  auto product = static_cast<int64_t>(pixels) * kUnitScale;
  auto divisor = static_cast<int64_t>(scale);
  return static_cast<int32_t>((product >= 0 ? product : product - divisor + 1) / divisor);
}

// A rectangle. The caller tracks which space it is in: a window's damage is in its buffer's pixels,
// the compositor's scene in the output's, and layout in logical units. Nothing here converts
// between them. Its position is signed, since a floating window can be partly past the left or top
// of its screen.
struct Rectangle {
  int32_t x = 0;
  int32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;

  constexpr bool operator==(const Rectangle &) const = default;

  constexpr bool empty() const { return width == 0 || height == 0; }
  constexpr int32_t right() const { return x + static_cast<int32_t>(width); }
  constexpr int32_t bottom() const { return y + static_cast<int32_t>(height); }

  // The intersection with `other`, empty if they do not overlap.
  constexpr Rectangle meet(const Rectangle &other) const {
    auto left = x > other.x ? x : other.x;
    auto top = y > other.y ? y : other.y;
    auto edge = right() < other.right() ? right() : other.right();
    auto foot = bottom() < other.bottom() ? bottom() : other.bottom();

    if (left >= edge || top >= foot) {
      return {};
    }

    return {left, top, static_cast<uint32_t>(edge - left), static_cast<uint32_t>(foot - top)};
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

    return {left, top, static_cast<uint32_t>(edge - left), static_cast<uint32_t>(foot - top)};
  }

  constexpr bool holds(const Rectangle &other) const {
    return !other.empty() && other.x >= x && other.y >= y && other.right() <= right() &&
           other.bottom() <= bottom();
  }
};
} // namespace desktop::window
