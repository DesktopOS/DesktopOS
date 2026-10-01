/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Touchpad gestures
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <cstdint>
#include <utility>
#include <vector>

// What a touchpad's fingers mean: cursor motion, scrolling, clicks and taps. Drivers report
// contacts (drivers/touchpad.capnp) and this turns them into the pointer reports the Seat already
// understands, so a touchpad and a mouse reach windows the same way. It has no schema or clock of
// its own, so recorded frames can drive it on the build machine. See drivers/i2c.md.
namespace desktop::compositor {

// One wheel detent in the units scrolling is reported in: windows receive 120ths of a detent, so a
// touchpad can scroll by less than one. See window.capnp's InputEvent.
constexpr int32_t kScrollDetent = 120;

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

// What one frame, or one step of coasting, does to the pointer. Motion is in output pixels and
// scrolling in 120ths of a wheel detent (kScrollDetent), positive away from the user and to the
// right, as window.capnp has them. Buttons are pointer.capnp's Button and ButtonAction values, in
// order, after the motion.
struct GestureOutput {
  int32_t dx = 0;
  int32_t dy = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
  std::vector<std::pair<uint16_t, uint8_t>> buttons;

  bool empty() const {
    return !dx && !dy && !scrollVertical && !scrollHorizontal && buttons.empty();
  }
};

struct GestureSettings {
  // Output pixels per logical pixel, the screen's scale over 120, so the pointer crosses the same
  // share of the screen at every scale.
  double scale = 1.0;

  // A multiplier on pointer motion, system.touchpad.speed.
  double speed = 1.0;

  // Whether a quick touch without movement clicks.
  bool tapToClick = true;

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
  // caller calls `coast` with its own clock every frame or so; a new touch ends it.
  bool coasting() const { return coasting_; }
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
  };

  struct Sample {
    uint64_t time;
    double dx;
    double dy;
  };

  double millimetersX(int32_t x) const;
  double millimetersY(int32_t y) const;
  void move(double dx, double dy, uint64_t time, GestureOutput &output);
  void scroll(double dx, double dy, GestureOutput &output);
  void endTouch(uint64_t time, GestureOutput &output);
  uint16_t buttonFor(unsigned fingers) const;

  TouchSurface surface_;
  GestureSettings settings_;
  double millimetersPerUnitX_ = 0;
  double millimetersPerUnitY_ = 0;

  std::vector<Tracked> tracked_;
  unsigned lastFingers_ = 0;
  uint64_t lastTime_ = 0;

  // Fractions of a pixel and of a 120th of a detent not yet reported.
  double remainderX_ = 0;
  double remainderY_ = 0;
  double scrollRemainderX_ = 0;
  double scrollRemainderY_ = 0;

  // The current touch, from the first finger down to the last up, for telling taps from the rest.
  bool touching_ = false;
  uint64_t touchStart_ = 0;
  unsigned mostFingers_ = 0;
  double farthest_ = 0;
  bool clicked_ = false;
  bool scrolled_ = false;

  uint16_t pressed_ = 0;
  bool buttonDown_ = false;

  // Recent scroll movement, for the speed a flick leaves behind.
  std::vector<Sample> scrollHistory_;
  bool coasting_ = false;
  uint64_t lastCoast_ = 0;
  double coastX_ = 0;
  double coastY_ = 0;
};
} // namespace desktop::compositor
