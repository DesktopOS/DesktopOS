/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchpad gestures
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include "pointer-acceleration.h"

#include <cstdint>
#include <utility>
#include <vector>

// What a touchpad's fingers mean: pointer input and workspace swipes. Drivers report contacts
// (drivers/touchpad.capnp); the compositor routes the resulting pointer reports through the Seat
// and workspace steps through its commands. It has no schema or clock of its own, so recorded
// frames can drive it on the build machine. See services/windows.md#input-devices.
namespace desktop::compositor {

// Where a scroll is in the gesture that made it, as window.capnp's ScrollPhase, by ordinal. A
// wheel's has none. Fingers on a touchpad begin, change and end, and then any coasting a flick left
// is momentum, and its end, which follows every end, the coasting's or at once, closes the gesture.
enum class ScrollPhase : uint8_t {
  kWheel,
  kBegan,
  kChanged,
  kEnded,
  kMomentum,
  kMomentumEnded,
};

// How fast fingers are moving, from their movement of the last few frames: millimeters across and
// down, at times in microseconds on the device's clock.
class FingerSpeed {
public:
  void moved(uint64_t time, double dx, double dy);
  void clear() { samples_.clear(); }

  // Millimeters a second across and down, or zero with too little movement to tell.
  std::pair<double, double> now() const;

private:
  struct Sample {
    uint64_t time;
    double dx;
    double dy;
  };
  std::vector<Sample> samples_;
};

// Scrolling that goes on after fingers leave the surface still moving, slowing to a stop, as both
// touchpads and touchscreens have it. Movement is in millimeters of finger travel and times in
// microseconds.
class Momentum {
public:
  // How far the scrolling fingers moved, at `time` on the device's clock.
  void moved(uint64_t time, double dx, double dy) { recent_.moved(time, dx, dy); }

  // The scrolling fingers lifted or changed: coasts on if they were still moving fast enough, and
  // forgets their movement either way.
  void release();
  void clear() { recent_.clear(); }

  bool coasting() const { return coasting_; }
  void stop() { coasting_ = false; }

  // How far coasting goes from the last step to `now`, on the caller's clock. The first step only
  // starts the clock. Coasting stops at the step that slows it below a crawl.
  std::pair<double, double> step(uint64_t now);

private:
  // Recent movement, for the speed a flick leaves behind.
  FingerSpeed recent_;
  bool coasting_ = false;
  uint64_t last_ = 0;
  double speedX_ = 0;
  double speedY_ = 0;
};

// A touchpad's surface, as Touchpad.describe gives it.
struct TouchSurface {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t widthMicrometers = 0;
  uint32_t heightMicrometers = 0;
  bool clickpad = true;
};

struct TouchContact {
  uint32_t identifier = 0;
  int32_t x = 0;
  int32_t y = 0;
  bool touching = false;
  bool finger = true;
};

// One frame, as Touchpad.read gives it. `time` is in microseconds.
struct TouchFrame {
  uint64_t time = 0;
  std::vector<TouchContact> contacts;
  bool button = false;
};

// Where a three-finger swipe between workspaces is. It begins once the fingers have moved far
// enough together to tell, changes with each frame after that, and ends as one lifts or another
// lands, or is cancelled as the button is pressed, which moves nothing.
enum class SwipePhase : uint8_t { kNone, kBegan, kChanged, kEnded, kCancelled };

// What one frame, or one step of coasting, does. Motion is in output pixels and
// scrolling in 120ths of a wheel detent (kScrollDetent), positive away from the user and to the
// right, as window.capnp has them. Buttons are pointer.capnp's Button and ButtonAction values, in
// order, after the motion.
struct GestureOutput {
  int32_t dx = 0;
  int32_t dy = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  // The phase of the scrolling above, when there is any: began, changed or momentum.
  ScrollPhase scrollPhase = ScrollPhase::kWheel;

  // The fingers that were scrolling stopped (kEnded), and the gesture, with any coasting, is over
  // (kMomentumEnded): the phases to report after the scrolling above, in order, with no distance.
  std::vector<ScrollPhase> scrollEnds;

  std::vector<std::pair<uint16_t, uint8_t>> buttons;

  // A swipe between workspaces: how far the fingers have gone since it began, in millimeters, and
  // as it ends, how fast they were going, in millimeters a second. Both are positive toward the
  // next workspace, which is leftward whatever natural scrolling is.
  SwipePhase swipe = SwipePhase::kNone;
  double swipeTravel = 0;
  double swipeSpeed = 0;

  bool empty() const {
    return !dx && !dy && !scrollVertical && !scrollHorizontal && scrollEnds.empty() &&
           buttons.empty() && (swipe == SwipePhase::kNone);
  }
};

struct GestureSettings {
  // Output pixels per logical pixel, the screen's scale over 120, so the pointer crosses the same
  // share of the screen at every scale.
  double scale = 1.0;

  // A multiplier on pointer motion, system.touchpad.speed.
  double speed = 1.0;

  // Whether a quick stroke moves the pointer further than a slow one over the same distance,
  // system.touchpad.acceleration.
  bool acceleration = true;

  // Whether a quick touch without movement clicks.
  bool tapToClick = true;

  // A multiplier on how long and how far a touch may last and move and still be a tap,
  // system.touchpad.tapSensitivity. Two fingers start scrolling only once they move farther than a
  // tap may, so this also sets how far they travel before scrolling begins.
  double tapSensitivity = 1.0;

  // Whether scrolled content follows the fingers, as on a touchscreen, rather than moving the way a
  // wheel turned the same direction would.
  bool naturalScrolling = true;
};

class Gestures {
public:
  Gestures(const TouchSurface &surface, const GestureSettings &settings);

  GestureOutput frame(const TouchFrame &frame);

  // The settings or the screen's scale changed. Applies from the next frame.
  void configure(const GestureSettings &settings) { settings_ = settings; }

  // Scrolling that continues after a two-finger flick, slowing to a stop. While `coasting()`, the
  // caller calls `coast` with its own clock every frame or so; a new touch ends it. The step that
  // stops it reports the gesture's end, as does the frame of a touch that interrupts it.
  bool coasting() const { return momentum_.coasting(); }
  GestureOutput coast(uint64_t now);

private:
  struct Tracked {
    uint32_t identifier = 0;
    double x = 0;
    double y = 0;
    double startX = 0;
    double startY = 0;
    bool palm = false;
    bool thumb = false;

    // Where it was when the contacts now down were first down together, or the button was pressed:
    // what a swipe, and movement with the button held, are measured from.
    double setStartX = 0;
    double setStartY = 0;

    // One of the two fingers scrolling with the button held, or that were.
    bool scrolls = false;
  };

  // What the fingers' movement does while the button is held.
  enum class Held : uint8_t {
    kUndecided, // not moved far enough to tell
    kDrag,
    kScroll,
  };

  // A finger's movement since the last frame, and whether it was a finger then too.
  struct Moved {
    uint32_t identifier;
    double dx;
    double dy;
    bool continued;
  };

  double millimetersX(int32_t x) const;
  double millimetersY(int32_t y) const;
  void move(double dx, double dy, uint64_t time, GestureOutput &output);
  void startHeld();
  void moveHeld(const std::vector<Moved> &moved, uint64_t time, GestureOutput &output);
  void scroll(double dx, double dy, GestureOutput &output);
  void endScroll(bool coasts, GestureOutput &output);
  void endTouch(uint64_t time, GestureOutput &output);
  double tapTravel() const;
  uint16_t buttonFor(unsigned fingers) const;

  TouchSurface surface_;
  GestureSettings settings_;
  double millimetersPerUnitX_ = 0;
  double millimetersPerUnitY_ = 0;

  std::vector<Tracked> tracked_;
  unsigned lastFingers_ = 0;

  // One finger's movement, as pointer motion.
  PointerMotion pointer_;

  // Fractions of a 120th of a detent not yet reported.
  double scrollRemainderX_ = 0;
  double scrollRemainderY_ = 0;

  // The current touch, from the first finger down to the last up, for telling taps from the rest.
  bool touching_ = false;
  uint64_t touchStart_ = 0;
  unsigned mostFingers_ = 0;
  double farthest_ = 0;
  bool clicked_ = false;
  bool scrolled_ = false;

  // A scroll has begun and its fingers have not stopped: the next scroll changes it rather than
  // beginning another.
  bool scrolling_ = false;

  // Two fingers' movement before it has gone far enough to be a scroll rather than a tap's
  // unsteadiness. Scrolling starts with all of it, so none is lost.
  double pendingScrollX_ = 0;
  double pendingScrollY_ = 0;

  // Once three fingers are down, fewer do not resume pointing or scrolling until they all lift.
  // swiped_ is set as they begin to swipe, which they do once in a touch, and following_ until the
  // swipe ends; swipeTravel_ and swipeSpeed_ are their movement since, rightward.
  bool swiping_ = false;
  bool swiped_ = false;
  bool following_ = false;
  double swipeTravel_ = 0;
  FingerSpeed swipeSpeed_;

  uint16_t pressed_ = 0;
  bool buttonDown_ = false;
  Held held_ = Held::kUndecided;

  Momentum momentum_;
};
} // namespace desktop::compositor
