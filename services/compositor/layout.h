/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// Which window is where.
//
// Logical units throughout: how big a window is and how many pixels it is made of are two
// different questions, and only the first one is this one's. Scene answers the second.
//
// A client never asks to be anywhere and is never told where it is, which is what makes tiling a
// change to this class rather than a change to the protocol. What is here now is the degenerate
// tiling: every window is given the whole screen and the most recent one covers the rest. That is
// a layout in its own right -- it is what a tiling window manager calls monocle -- rather than a
// shape something has to be rescued from later.
class Layout {
public:
  // The screen, in logical units.
  void resize(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // On top of the windows already here. Adding one that is already here does nothing, rather than
  // raising it: nothing yet decides that a window should be raised, and doing it silently here
  // would be this class having an opinion it was not asked for.
  void add(uint32_t window);
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // Where a window goes. Empty for one this does not place, which is how a caller asks whether it
  // is placed at all.
  Rectangle areaOf(uint32_t window) const;

  // Bottom to top, which is the order they are drawn in.
  const std::vector<uint32_t> &order() const { return windows_; }

private:
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  std::vector<uint32_t> windows_;
};
} // namespace desktop::compositor
