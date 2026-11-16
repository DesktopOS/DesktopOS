/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows placed by hand
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "frame.h"
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// Where a window `width` by `height` goes beside `parent`, in an area `areaWidth` by `areaHeight`,
// as a modeless dialog opens: right of it with `gap` between where there is room, or else left of
// it, or else as far toward the side with more room as the area allows, so it covers as little of
// its parent as it can. Its middle is level with the parent's, held inside the area, as is all of
// it, shrunk if it must be.
Rectangle besideArea(const Rectangle &parent, uint32_t width, uint32_t height, uint32_t areaWidth,
                     uint32_t areaHeight, uint32_t gap);

// The floating layer: framed windows above the tiled ones, each where the person put it and as
// large as they made it, overlapping in the order they were last raised. See services/windows.md.
//
// Logical units within the area below the panel, like Layout. Every window is held wholly inside
// that area: moved back first, and shrunk only if it still does not fit, never below the frame's
// minimum size unless the area itself is smaller.
class Floating {
public:
  // The area windows float in. Every window is held inside it again.
  void resize(uint32_t width, uint32_t height);

  // Adds a window on top at `area`, held inside. Adding an existing window does nothing.
  void add(uint32_t window, const Rectangle &area);
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // A window's area, or empty for one not held.
  Rectangle areaOf(uint32_t window) const;

  // Puts a window on top. True if that changed the order.
  bool raise(uint32_t window);

  // Gives a window a new area, held inside, keeping its place in the order.
  void reshape(uint32_t window, const Rectangle &area);

  // Moves a window's top-left corner, held inside.
  void move(uint32_t window, int32_t x, int32_t y);

  // Moves the edges `grip` names to `x` and `y`, as Layout::divide does for dividers: every edge of
  // a floating window moves. The opposite edges stay put, and the window keeps the frame's minimum
  // size and stays inside.
  void stretch(uint32_t window, Part grip, int32_t x, int32_t y);

  // Bottom to top.
  std::vector<uint32_t> order() const;

private:
  struct Entry {
    uint32_t window;
    Rectangle area;
  };

  Entry *find(uint32_t window);
  const Entry *find(uint32_t window) const;

  // `area` moved and, if need be, shrunk to lie inside the floating area.
  Rectangle hold(int64_t x, int64_t y, int64_t width, int64_t height) const;

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // Bottom to top.
  std::vector<Entry> windows_;
};
} // namespace desktop::compositor
