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
// different questions, and only the first one is this one's. Scene answers the second, and the
// rectangles here are the whole of a window -- the frame around it included, because the frame is
// the compositor's and it is what a person drags.
//
// A client never asks to be anywhere and is never told where it is, which is what makes tiling a
// change to this class rather than a change to the protocol. A window arrives filling the screen
// and follows it; one that has been dragged or resized keeps what it was given until it is
// maximized again. That is the honest description of what happens: the windows do not negotiate,
// they are placed, and a drag is a person placing one.
class Layout {
public:
  // The smallest a window may be dragged to, in logical units. Small enough to be worth allowing
  // and large enough that what is left is still a window: a caption with its buttons, and a line or
  // two of whatever is inside.
  static constexpr uint32_t kMinimumWidth = 200;
  static constexpr uint32_t kMinimumHeight = 120;

  // The screen, in logical units. The windows that fill it follow; the ones that do not are held
  // inside it.
  void resize(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // On top of the windows already here, filling the screen. Adding one that is already here does
  // nothing, rather than raising it: nothing yet decides that a window should be raised, and doing
  // it silently here would be this class having an opinion it was not asked for.
  void add(uint32_t window);
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // Says where a window is now, which is what a drag on its frame amounts to. The rectangle is
  // clamped to the minimum and held inside the screen, and the window stops filling it.
  void place(uint32_t window, const Rectangle &area);

  // Back to filling the screen, or back to whatever it was before it did.
  void maximize(uint32_t window, bool maximized);
  bool maximized(uint32_t window) const;

  // Where a window goes. Empty for one this does not place, which is how a caller asks whether it
  // is placed at all.
  Rectangle areaOf(uint32_t window) const;

  // Bottom to top, which is the order they are drawn in.
  std::vector<uint32_t> order() const;

private:
  struct Placed {
    uint32_t window = 0;

    // What it was last given by hand, which is what maximizing it remembers and restoring it gives
    // back. Empty until somebody has moved it.
    Rectangle area;
    bool maximized = true;
  };

  const Placed *find(uint32_t window) const;
  Placed *find(uint32_t window);

  // The rectangle a window may actually have: at least the minimum, no larger than the screen, and
  // far enough inside it that the caption is still somewhere a pointer can reach.
  Rectangle allow(const Rectangle &area) const;

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // Bottom to top. One vector rather than an order beside a table of rectangles, because two of
  // them are two things to keep saying the same thing.
  std::vector<Placed> windows_;
};
} // namespace desktop::compositor
