/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pointer acceleration
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// How far the pointer moves for a device's movement, and how far content scrolls for a wheel's
// turn, given how fast each moves. Like gestures.h it has no clock or settings of its own: times
// are microseconds passed in with each report, so recorded reports can drive it on the build
// machine. See services/windows.md#pointer-acceleration.
namespace desktop::compositor {

// One wheel detent in the units scrolling is reported in: windows receive 120ths of a detent, so a
// touchpad can scroll by less than one. See window.capnp's InputEvent.
constexpr int32_t kScrollDetent = 120;

// One point of a gain curve: at `speed`, movement is multiplied by `gain`.
struct GainPoint {
  double speed;
  double gain;
};

// The gain at a speed: linear between the curve's points, which rise in speed, and the first or
// last point's gain beyond them. Every curve here has gains that never fall, so a faster movement
// always goes further than a slower one over the same distance.
double gainAt(std::span<const GainPoint> curve, double speed);

// How fast a device moves, measured over its recent reports rather than the last alone, since one
// report's interval jitters with the bus and a finger's frames with its unsteadiness. A pause, a
// clock that went backward or a turn of more than a right angle starts the measurement again.
class SpeedTracker {
public:
  // Reports are measured over `window` and belong to one movement while no two are further apart
  // than `pause`, both in microseconds.
  SpeedTracker(uint64_t window, uint64_t pause) : window_(window), pause_(pause) {}

  // A movement of (dx, dy) reported at `time`. Returns the speed in the same units per second, or
  // zero for the first report of a movement, whose own interval is unknown. Reports sharing one
  // time, as a batch delivered by one interrupt can, are measured together; while no time has
  // passed since the measurement started, the speed last measured stands.
  double add(double dx, double dy, uint64_t time);

  void reset();

private:
  struct Sample {
    uint64_t time;
    double dx;
    double dy;
  };

  uint64_t window_;
  uint64_t pause_;
  std::vector<Sample> samples_;
  double speed_ = 0;
};

// What a kind of device's movement is worth: its units, and its gain with acceleration on and off.
struct MotionProfile {
  // Device units in a millimeter of travel, which turns its reports into the speed the curve reads.
  double unitsPerMillimeter = 1.0;

  // Logical pixels per device unit at a gain of one and a speed setting of one.
  double pixelsPerUnit = 1.0;

  // The gain with acceleration off.
  double flatGain = 1.0;

  // The gain with acceleration on, against speed in millimeters per second.
  std::span<const GainPoint> curve;
};

struct MotionSettings {
  // A multiplier on every movement, at every speed: system.mouse.speed or system.touchpad.speed.
  double speed = 1.0;

  // Whether the gain follows the profile's curve rather than staying at its flat gain.
  bool acceleration = true;

  // Output pixels per logical pixel, the screen's scale over 120, so the pointer crosses the same
  // share of the screen at every scale.
  double scale = 1.0;
};

// A mouse whose resolution is not known is taken to count this many times an inch, as libinput
// assumes; most mice sold now count 800 to 1600 times. Only where on the curve its movement falls
// depends on this: a count is worth the same pixels at every resolution, as on Windows, so a
// mouse's own resolution button still changes its speed.
constexpr double kNominalCountsPerInch = 1000.0;

// A mouse, in counts: one logical pixel each at a gain of one, which acceleration off gives. With
// it on, careful movement below 4 mm/s is halved for precision, rising to one to one at 40 mm/s,
// an ordinary movement, and to two and a half times at 300 mm/s and above, so a quick movement
// crosses a screen. Starting values, to be tuned by feel.
inline constexpr GainPoint kMouseCurve[] = {{4.0, 0.5}, {40.0, 1.0}, {300.0, 2.5}};

MotionProfile mouseProfile(double countsPerInch = kNominalCountsPerInch);

// A pointing stick: the mouse's curve and a pixel a count, but its counts measure how hard it is
// pushed rather than how far anything moved, so its speed is a notional one, taken as eight counts
// a millimeter, the resolution the PS/2 driver sets. That puts a light push, a count or so a
// report, on the curve's slow part and a firm one on its fast part. Starting values, to be tuned
// on the HP EliteBook 745 G6.
constexpr double kStickCountsPerMillimeter = 8.0;

MotionProfile stickProfile();

// A touchpad, in millimeters of finger travel: four logical pixels a millimeter at and below
// 25 mm/s, rising to sixteen at 225 mm/s and above. Chosen by feel on the HP EliteBook 745 G6,
// whose surface is 106 mm wide. With acceleration off it is eight a millimeter, the gain of a
// stroke at about 90 mm/s.
inline constexpr GainPoint kTouchpadCurve[] = {{25.0, 1.0}, {225.0, 4.0}};

MotionProfile touchpadProfile();

// Turns one device's relative movement into output pixels.
class PointerMotion {
public:
  explicit PointerMotion(const MotionProfile &profile);

  // A movement of (dx, dy) device units reported at `time`, in whole output pixels. The fraction of
  // a pixel left over is carried into the next movement, so a gain below one still moves.
  std::pair<int32_t, int32_t> move(double dx, double dy, uint64_t time,
                                   const MotionSettings &settings);

  // Forgets the fraction carried and the speed measured, as when relative pointer capture takes the
  // device's raw movement.
  void reset();

private:
  MotionProfile profile_;
  SpeedTracker tracker_;
  double remainderX_ = 0;
  double remainderY_ = 0;
};

// Wheel acceleration, in detents a second: a detent at a time, or turns up to 12 a second, scroll
// a detent each, so careful scrolling is exact; a quicker spin goes further, up to four detents
// each at 60 a second and above. Starting values, to be tuned by feel.
inline constexpr GainPoint kWheelCurve[] = {{12.0, 1.0}, {60.0, 4.0}};

// Turns one device's wheel detents into the 120ths of a detent windows scroll by.
class WheelMotion {
public:
  WheelMotion();

  // Detents turned at `time`, positive away from the user and to the right, in 120ths. Without
  // acceleration each is a whole kScrollDetent.
  std::pair<int32_t, int32_t> turn(int32_t vertical, int32_t horizontal, uint64_t time,
                                   bool acceleration);

  void reset();

private:
  struct Axis {
    SpeedTracker tracker;
    double remainder = 0;
  };

  static int32_t turn(Axis &axis, int32_t detents, uint64_t time, bool acceleration);

  Axis vertical_;
  Axis horizontal_;
};
} // namespace desktop::compositor
