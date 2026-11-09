/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU hardware cursor
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// What the first pipe's cursor registers hold, as amdgpu wrote them for its own cursor in the
// laptop's register trace. Arithmetic only, so it is tested on the build machine. See The display
// engine in the README.
namespace desktop::amdgpu {

// Every cursor image is this many pixels a side and rows apart, the one size in the trace. A
// smaller one is drawn into its top left corner, with the rest clear.
inline constexpr uint32_t kCursorSide = 256;
inline constexpr size_t kCursorBytes = size_t{kCursorSide} * kCursorSide * 4;

// CURSOR_SIZE: width in the top half, height in the bottom.
inline constexpr uint32_t kCursorSize = (kCursorSide << 16) | kCursorSide;
// CURSOR_CONTROL: two lines a chunk, a 256-pixel pitch, premultiplied 32-bit color, not enabled.
inline constexpr uint32_t kCursorControl = 0x01020200;
inline constexpr uint32_t kCursorEnable = 0x00000001;
// CURSOR_SETTINGS: CURSOR0_CHUNK_HDL_ADJUST.
inline constexpr uint32_t kCursorSettings = 0x00000300;
// CURSOR0_CONTROL in the pipe's color block: its mode, premultiplied alpha.
inline constexpr uint32_t kCursorColorModeMask = 0x00000070;
inline constexpr uint32_t kCursorColorMode = 0x00000020;

// What the cursor's requests are delivered by, in reference clocks: DCN_CUR0_TTU_CNTL0's fixed
// quality of service and REFCYC_PER_REQ_DELIVERY, and CNTL1's for the prefetch, from when amdgpu
// set up this panel's mode. Firmware has no cursor, so what it left is not to be relied on.
inline constexpr uint32_t kCursorTtuCntl0 = 0x080058a0;
inline constexpr uint32_t kCursorTtuCntl1 = 0x0000574f;

// The DCHUB reference clock, in kHz, which hubp1_cursor_set_position scales the cursor's position
// by. It is the only clock the trace's CURSOR_DST_OFFSET of 330 at x=955 fits.
inline constexpr uint32_t kCursorReferenceKhz = 48'000;

// What the position registers hold for a cursor image, as amdgpu_dm's get_cursor_position and
// hubp1_cursor_set_position compute it. `visible` is false when none of the image is on screen.
struct CursorPlacement {
  bool visible = false;
  uint32_t position = 0;
  uint32_t hotspot = 0;
  uint32_t destination = 0;
};

// The placement of an image `width` by `height` whose top left corner is at (`left`, `top`) on a
// `screenWidth` by `screenHeight` output. Part of the image past the left or top edge is cut off
// by the hot spot registers. `pixelClockKhz` of zero means it is not known, and the destination
// offset, a request deadline, is left at the start of the line.
constexpr CursorPlacement placeCursor(int32_t left, int32_t top, uint32_t width, uint32_t height,
                                      uint32_t screenWidth, uint32_t screenHeight,
                                      uint32_t pixelClockKhz) {
  CursorPlacement placement;
  if ((left >= static_cast<int64_t>(screenWidth)) || (top >= static_cast<int64_t>(screenHeight)) ||
      (static_cast<int64_t>(left) + width <= 0) || (static_cast<int64_t>(top) + height <= 0)) {
    return placement;
  }
  placement.visible = true;

  auto clippedLeft = left < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(left)) : 0u;
  auto clippedTop = top < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(top)) : 0u;
  auto x = left < 0 ? 0u : static_cast<uint32_t>(left);
  auto y = top < 0 ? 0u : static_cast<uint32_t>(top);
  placement.position = (x << 16) | y;
  placement.hotspot = (clippedLeft << 16) | clippedTop;
  placement.destination =
      pixelClockKhz ? static_cast<uint32_t>(uint64_t{x} * kCursorReferenceKhz / pixelClockKhz) : 0;
  return placement;
}
} // namespace desktop::amdgpu
