/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchscreen gestures
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include "gestures.h"

#include <cstdint>
#include <vector>

// What fingers on a touchscreen mean: the mouse input a person touching would otherwise have made
// with a mouse. Drivers report contacts (drivers/touchscreen.capnp); the compositor routes the
// resulting pointer reports through the Seat onto the display the glass covers. It has no schema or
// clock of its own, so recorded frames can drive it on the build machine. See
// services/windows.md#touchscreens.
namespace desktop::compositor {

// A touchscreen's surface, as Touchscreen.describe gives it.
struct TouchscreenSurface {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t widthMicrometers = 0;
  uint32_t heightMicrometers = 0;
};

// One frame, as Touchscreen.read gives it: `time` on the device's clock, which movement speed is
// measured by, and `arrived` on the monotonic clock, which taps and holds are timed by, both in
// microseconds.
struct TouchscreenFrame {
  uint64_t time = 0;
  uint64_t arrived = 0;
  std::vector<TouchContact> contacts;
};

// One report for Screen::pointer: when `moves`, the pointer goes to `x` and `y` in the surface's
// units first; then the button and scrolling, as GestureOutput has them.
struct TouchPointer {
  bool moves = false;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t button = 0;
  uint8_t action = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
  ScrollPhase scrollPhase = ScrollPhase::kWheel;
};

// The size of the area touches land on, in logical units per unit of the surface. Fingers scroll
// content by as far as they move over it.
struct TouchscreenScale {
  double logicalPerUnitX = 0;
  double logicalPerUnitY = 0;
};

class TouchscreenGestures {
public:
  explicit TouchscreenGestures(const TouchscreenSurface &surface);

  // The area touches land on changed size. Applies from the next frame.
  void configure(const TouchscreenScale &scale);

  std::vector<TouchPointer> frame(const TouchscreenFrame &frame);

  // While one finger is down and has neither pressed nor scrolled, when holding it still presses,
  // on the monotonic clock; otherwise zero. The caller calls `wait` with its own clock once that
  // time has come.
  uint64_t deadline() const;
  std::vector<TouchPointer> wait(uint64_t now);

  // Scrolling that continues after a flick, as Gestures::coast.
  bool coasting() const { return momentum_.coasting(); }
  std::vector<TouchPointer> coast(uint64_t now);

  // The touches can land nowhere now, as with the display they cover turned off: releases what
  // they hold, ends any scrolling, and ignores them until they all lift.
  std::vector<TouchPointer> cancel();

private:
  enum class Mode : uint8_t {
    kIdle,    // nothing down
    kPending, // one finger down that has not pressed yet: a tap, a press, a scroll or a second
              // finger
    kPressed, // one finger holding the left button and moving the pointer
    kOne,     // one finger scrolling
    kTwo,     // two fingers, scrolling once they move
    kInert,   // ignored until every finger lifts
  };

  struct Finger {
    uint32_t identifier = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t startX = 0;
    int32_t startY = 0;
  };

  const Finger *find(uint32_t identifier) const;
  double millimeters(int32_t dx, int32_t dy) const;
  void land(const TouchscreenFrame &frame, std::vector<TouchPointer> &output);
  void press(std::vector<TouchPointer> &output);
  void startTwo();
  void startScroll(double x, double y);
  void moveTwo(const TouchscreenFrame &frame, std::vector<TouchPointer> &output);
  void follow(const TouchscreenFrame &frame, double x, double y, std::vector<TouchPointer> &output);
  bool scroll(double dx, double dy, ScrollPhase phase, std::vector<TouchPointer> &output);
  void endScroll(bool coasts, std::vector<TouchPointer> &output);
  void lifted(uint64_t arrived, std::vector<TouchPointer> &output);
  TouchPointer at(int32_t x, int32_t y);

  TouchscreenSurface surface_;
  TouchscreenScale scale_;
  double millimetersPerUnitX_ = 0;
  double millimetersPerUnitY_ = 0;

  Mode mode_ = Mode::kIdle;
  std::vector<Finger> fingers_;
  // Contacts the device judged not to be fingers, such as a palm, ignored until they lift.
  std::vector<uint32_t> palms_;

  // The finger that points, where it landed, which a tap clicks and a drag starts from, and when.
  uint32_t pointing_ = 0;
  int32_t landX_ = 0;
  int32_t landY_ = 0;
  uint64_t landed_ = 0;

  // Where the pointer was last put, and whether the pressed finger has moved far enough to move it.
  int32_t pointerX_ = 0;
  int32_t pointerY_ = 0;
  bool dragging_ = false;

  // The last tap, which a tap soon after and near it clicks on again, so the two make a double
  // click where a mouse's would.
  uint64_t tapped_ = 0;
  int32_t tapX_ = 0;
  int32_t tapY_ = 0;

  // Whether the touch began by stopping a flick, which leaves it only scrolling.
  bool caught_ = false;

  // Two fingers: which. Scrolling: the point it follows, the first finger or the one midway between
  // two; whether two fingers are still a tap; and whether the fingers have moved far enough to
  // scroll and have reported scrolling that has not ended.
  uint32_t second_ = 0;
  double middleX_ = 0;
  double middleY_ = 0;
  bool tapping_ = false;
  bool scrolled_ = false;
  bool scrolling_ = false;
  double pendingScrollX_ = 0;
  double pendingScrollY_ = 0;
  double scrollRemainderX_ = 0;
  double scrollRemainderY_ = 0;

  Momentum momentum_;
};
} // namespace desktop::compositor
