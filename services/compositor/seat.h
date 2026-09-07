/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// What a window is told. The same set services/compositor/window.capnp carries, named again here
// because this class has no schema in it -- which is what lets every routing rule below be a test
// on the build machine, the way Input and Escape are testable without a screen.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,
};

// One thing that happened, in the coordinates of whichever window it is going to.
//
// `code` is the ordinal of the Key or the Button the device class named, carried as a number so
// that this file needs neither enum. The compositor casts it back on the way to the wire, which is
// the one place the two spellings meet.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t code = 0;

  // The ordinal of the KeyAction or the ButtonAction, carried rather than collapsed to a flag: a
  // key has three of them and autorepeat is one, which a line editor tells apart from a press.
  uint8_t action = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
};

struct Delivery {
  uint32_t window = 0;
  Event event;
};

// A window and where it is, in the output's pixels, with the scale it was given.
//
// Two rectangles, because a window is two things to a pointer. `frame` is the whole of it, chrome
// included, and is what decides which window is under the pointer -- the caption is part of the
// window even though nothing of the client is there. `content` is what a client's coordinates are
// measured against, and it is the only part of a window an event ever reaches it from.
struct Placement {
  uint32_t window = 0;
  Rectangle frame;
  Rectangle content;
  uint32_t scale = kUnitScale;
};

// One pointer, one keyboard, one focus.
//
// There is one of each device and one screen, so there is one of these -- the same arrangement the
// console's Input has, for the same reason. What it owns is the cursor: a driver reports what its
// device reported and nothing more, because turning motion into a position needs to know how large
// the screen is and only this knows that.
//
// Two focuses, not one. The keyboard's follows the layout; the pointer's follows the pointer. They
// are the same window whenever one window covers the screen, which is every arrangement there is
// today -- but they are different questions, and a system that had only one of them would have to
// grow the other rather than rename it.
class Seat {
public:
  // The screen, in the output's pixels. The cursor is kept inside it.
  void attach(uint32_t width, uint32_t height);

  // What the pointer device counts in. An absolute device's range is scaled onto the screen; a
  // relative one moves the cursor by what it reports and has no range to give.
  void axes(bool absolute, uint32_t width, uint32_t height);
  bool absolute() const { return absolute_; }

  // The windows, bottom to top. Called after every layout, and it is what can change which window
  // is being typed at or pointed at -- so it answers deliveries like everything else here.
  void place(std::vector<Placement> windows, std::vector<Delivery> &into);

  // One pointer report, as drivers/pointer.capnp describes it. `motion` is none, absolute or
  // relative in that order, matching the wire enum.
  void pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
               int32_t scrollVertical, int32_t scrollHorizontal, std::vector<Delivery> &into);

  // One key, which goes to whichever window is being typed at and nowhere when that is nobody.
  void key(uint16_t code, uint8_t action, std::vector<Delivery> &into);

  // Where the cursor is, in the output's pixels.
  int32_t x() const { return x_; }
  int32_t y() const { return y_; }

  // Whether the pointer has ever said where it is. Nothing draws a cursor before it has: a pointer
  // that has not moved is a pointer whose position would be a guess.
  bool placed() const { return placed_; }

  // Who is being typed at, and who is being pointed at. Zero is nobody.
  uint32_t focus() const { return focus_; }
  uint32_t over() const { return over_; }

private:
  // The window under a point, or zero. Topmost first, because that is what is seen.
  uint32_t windowAt(int32_t x, int32_t y) const;
  const Placement *placementOf(uint32_t window) const;

  // The point, in a window's own logical units. A window is measured in those, so what it is
  // pointed at is in those too -- damage is in pixels because it describes memory, and this
  // describes a place in a picture.
  void localTo(const Placement &placement, int32_t &x, int32_t &y) const;

  void enter(uint32_t window, std::vector<Delivery> &into);
  void leave(std::vector<Delivery> &into);
  void refocus(uint32_t window, std::vector<Delivery> &into);

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  bool absolute_ = false;
  uint32_t axisWidth_ = 0;
  uint32_t axisHeight_ = 0;

  int32_t x_ = 0;
  int32_t y_ = 0;
  bool placed_ = false;

  std::vector<Placement> windows_;
  uint32_t focus_ = 0;
  uint32_t over_ = 0;
};
} // namespace desktop::compositor
