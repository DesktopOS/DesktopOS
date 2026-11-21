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
// Logical units within the area below the panel, like Layout. No window is larger than that area or
// smaller than the frame's minimum size, unless the area itself is smaller. A window is placed
// wholly inside the area, moved back first and shrunk only if it still does not fit. Moving or
// stretching one keeps it within reach instead: its caption below the area's top and above its
// bottom, and at least kReach of it across the area, so it can be partly past any edge but the top.
class Floating {
public:
  // How much of a window's width a move leaves inside the area, in logical units: enough of its
  // caption beside the buttons to drag it back by.
  static constexpr uint32_t kReach = 100;

  // The area windows float in. Each window is held again, inside along an axis it was wholly
  // inside along, and within reach along one it was partly past.
  void resize(uint32_t width, uint32_t height);

  // Adds a window on top at `area`, held inside. Adding an existing window does nothing.
  void add(uint32_t window, const Rectangle &area);
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // A window's area, or empty for one not held.
  Rectangle areaOf(uint32_t window) const;

  // Puts a window on top. True if that changed the order.
  bool raise(uint32_t window);

  // Gives a window a new area, keeping its place in the order. It is held as resize() holds it, so
  // one a person moved partly past an edge is not pulled back by its client resizing it.
  void reshape(uint32_t window, const Rectangle &area);

  // Moves a window's top-left corner, held within reach.
  void move(uint32_t window, int32_t x, int32_t y);

  // Moves the edges `grip` names to `x` and `y`, as Layout::divide does for dividers: every edge of
  // a floating window moves. The opposite edges stay put, and a moving edge stops at the area's
  // edge, at the frame's minimum size and at the area's size. The window is held within reach.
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

  // `area` shrunk as hold() shrinks it, and moved only as far as keeps it within reach.
  Rectangle reach(int64_t x, int64_t y, int64_t width, int64_t height) const;

  // Along which axes a window lies wholly inside the floating area.
  struct Inside {
    bool across;
    bool down;
  };
  Inside inside(const Rectangle &area) const;

  // `area` held inside along each axis `before` says, and within reach along the others.
  Rectangle keep(Inside before, const Rectangle &area) const;

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // Bottom to top.
  std::vector<Entry> windows_;
};
} // namespace desktop::compositor
