/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pointer acceleration tests
 **********************************************************/
#include "pointer-acceleration.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>

using namespace desktop::compositor;

namespace {
constexpr double kCountsPerMillimeter = kNominalCountsPerInch / 25.4;

// A pointer's measuring window and pause, as pointer-acceleration.cpp has them.
constexpr uint64_t kWindow = uint64_t{30} * 1000;
constexpr uint64_t kPause = uint64_t{50} * 1000;

// Moves a mouse to the right at `speed` mm/s for `milliseconds`, reporting `rate` times a second
// in whole counts, as a device does, and returns how far the pointer went in output pixels. A
// lead-in of `lead` milliseconds at the same speed comes first and is not counted, so the
// measurement is of a movement already under way rather than of one starting from rest.
int32_t stroke(PointerMotion &motion, const MotionSettings &settings, double speed,
               uint64_t milliseconds, double rate, uint64_t lead = 40) {
  auto interval = static_cast<uint64_t>(1e6 / rate);
  int32_t moved = 0;
  double sent = 0;
  for (uint64_t time = interval; time <= (lead + milliseconds) * 1000; time += interval) {
    auto due = std::floor(speed * static_cast<double>(time) / 1e6 * kCountsPerMillimeter);
    auto x = motion.move(due - sent, 0, 1000000 + time, settings).first;
    sent = due;
    if (time > lead * 1000) {
      moved += x;
    }
  }
  return moved;
}

// The counts a mouse moving at `speed` reports over `milliseconds`.
double counts(double speed, uint64_t milliseconds) {
  return speed * static_cast<double>(milliseconds) / 1000 * kCountsPerMillimeter;
}

// Between points the gain is linear, and beyond the ends it is the end's.
void testCurve() {
  constexpr GainPoint kCurve[] = {{10, 1}, {20, 3}};
  assert(gainAt(kCurve, 0) == 1);
  assert(gainAt(kCurve, 10) == 1);
  assert(gainAt(kCurve, 15) == 2);
  assert(gainAt(kCurve, 20) == 3);
  assert(gainAt(kCurve, 100) == 3);
  assert(gainAt({}, 5) == 1);
}

// Every curve's gain never falls, so a faster movement goes further.
void testCurvesRise() {
  for (auto curve :
       {std::span<const GainPoint>(kMouseCurve), std::span<const GainPoint>(kTouchpadCurve),
        std::span<const GainPoint>(kWheelCurve)}) {
    for (size_t i = 1; i < curve.size(); ++i) {
      assert(curve[i].speed > curve[i - 1].speed);
      assert(curve[i].gain >= curve[i - 1].gain);
    }
  }
}

// Speed is measured from the reports' times, not their count: a movement reported a thousand times
// a second has the speed of the same movement reported 125 times.
void testSpeedFromTimes() {
  for (double rate : {125.0, 1000.0}) {
    SpeedTracker tracker(kWindow, kPause);
    auto interval = static_cast<uint64_t>(1e6 / rate);
    auto step = 100.0 / rate; // 100 units a second
    assert(tracker.add(step, 0, 1000000) == 0);
    double speed = 0;
    for (uint64_t i = 1; i < 20; ++i) {
      speed = tracker.add(step, 0, 1000000 + i * interval);
    }
    assert(std::abs(speed - 100) < 1);
  }
}

// A pause or a reversal starts measuring again, so the first report after it has no speed.
void testSpeedRestarts() {
  SpeedTracker tracker(kWindow, kPause);
  tracker.add(1, 0, 1000000);
  assert(tracker.add(1, 0, 1010000) > 0);
  assert(tracker.add(1, 0, 1100000) == 0);
  assert(tracker.add(1, 0, 1110000) > 0);
  assert(tracker.add(-1, 0, 1120000) == 0);
  assert(tracker.add(-1, 0, 1130000) > 0);

  // Reports at the time the measurement started have no interval to divide by, and are counted
  // once one comes later.
  SpeedTracker batched(kWindow, kPause);
  batched.add(1, 0, 1000000);
  assert(batched.add(1, 0, 1000000) == 0);
  assert(batched.add(1, 0, 1010000) == 200);
}

// With acceleration off a mouse moves one logical pixel a count times the speed and scale, at any
// speed.
void testFlat() {
  for (auto [speed, milliseconds] : {std::pair{5.0, 2000ull}, {50.0, 400ull}, {500.0, 40ull}}) {
    PointerMotion motion(mouseProfile());
    auto moved = stroke(motion, {.acceleration = false}, speed, milliseconds, 125);
    assert(std::abs(moved - counts(speed, milliseconds)) <= 1);
  }

  PointerMotion motion(mouseProfile());
  auto moved = stroke(motion, {.speed = 0.5, .acceleration = false, .scale = 2.0}, 50, 400, 125);
  assert(std::abs(moved - counts(50, 400)) <= 1);
}

// With it on, a careful movement goes less far than a flat one, an ordinary one about as far, and a
// quick one further.
void testMouseAcceleration() {
  PointerMotion slow(mouseProfile());
  assert(stroke(slow, {}, 2, 5000, 125) < 0.6 * counts(2, 5000));

  PointerMotion ordinary(mouseProfile());
  assert(std::abs(stroke(ordinary, {}, 40, 640, 125) - counts(40, 640)) <= 15);

  PointerMotion quick(mouseProfile());
  assert(stroke(quick, {}, 400, 64, 125) > 2 * counts(400, 64));
}

// The report rate does not change how far a movement goes.
void testReportRate() {
  for (auto [speed, milliseconds] : {std::pair{10.0, 3000ull}, {100.0, 320ull}, {300.0, 80ull}}) {
    PointerMotion slowly(mouseProfile());
    PointerMotion quickly(mouseProfile());
    auto at125 = stroke(slowly, {}, speed, milliseconds, 125);
    auto at1000 = stroke(quickly, {}, speed, milliseconds, 1000);
    assert(std::abs(at125 - at1000) <= at125 / 50 + 2);
  }
}

// The speed setting multiplies the motion at every speed.
void testSpeedSetting() {
  for (auto [speed, milliseconds] : {std::pair{5.0, 2000ull}, {100.0, 320ull}}) {
    PointerMotion normal(mouseProfile());
    PointerMotion doubled(mouseProfile());
    auto once = stroke(normal, {}, speed, milliseconds, 125);
    auto twice = stroke(doubled, {.speed = 2.0}, speed, milliseconds, 125);
    assert(std::abs(twice - 2 * once) <= 2);
  }
}

// A mouse of higher resolution reports more counts for the same movement, each worth the same, but
// its movement falls on the curve by its real speed.
void testResolution() {
  PointerMotion nominal(mouseProfile());
  PointerMotion fine(mouseProfile(2000));
  for (uint64_t i = 1; i <= 10; ++i) {
    nominal.move(4, 0, 1000000 + i * 8000, {});
    fine.move(4, 0, 1000000 + i * 8000, {});
  }
  // 4 counts every 8 ms is 12.7 mm/s at 1000 counts an inch and half that at 2000.
  auto atNominal = nominal.move(400, 0, 1088000, {}).first;
  auto atFine = fine.move(400, 0, 1088000, {}).first;
  assert(atFine < atNominal);
}

// Slow movement is not lost: the fraction of a pixel is carried.
void testRemainder() {
  PointerMotion motion(mouseProfile());
  int32_t moved = 0;
  for (uint64_t i = 1; i <= 100; ++i) {
    moved += motion.move(1, 0, 1000000 + i * 100000, {}).first;
  }
  assert(moved == 50);

  motion.reset();
  assert(motion.move(1, 0, 20000000, {}).first == 0);
}

// The touchpad's curve, in millimeters: four logical pixels a millimeter while slow, sixteen fast,
// eight with acceleration off.
void testTouchpad() {
  PointerMotion slow(touchpadProfile());
  int32_t moved = 0;
  for (uint64_t i = 1; i <= 100; ++i) {
    moved += slow.move(0.1, 0, 1000000 + i * 7100, {}).first;
  }
  assert(std::abs(moved - 40) <= 1);

  PointerMotion fast(touchpadProfile());
  moved = 0;
  for (uint64_t i = 1; i <= 10; ++i) {
    moved += fast.move(3, 0, 1000000 + i * 7100, {}).first;
  }
  assert(std::abs(moved - (12 + 9 * 48)) <= 1);

  PointerMotion flat(touchpadProfile());
  moved = 0;
  for (uint64_t i = 1; i <= 10; ++i) {
    moved += flat.move(3, 0, 1000000 + i * 7100, {.acceleration = false}).first;
  }
  assert(std::abs(moved - 240) <= 1);
}

// Sums a run of single detents a fixed interval apart.
int32_t spin(WheelMotion &wheel, int detents, uint64_t interval, bool acceleration = true,
             int direction = 1, uint64_t start = 1000000) {
  int32_t scrolled = 0;
  for (uint64_t i = 0; i < static_cast<uint64_t>(detents); ++i) {
    scrolled += wheel.turn(direction, 0, start + i * interval, acceleration).first;
  }
  return scrolled;
}

// A detent at a time, or a slow turn, scrolls a detent each; a quick spin scrolls further.
void testWheel() {
  WheelMotion wheel;
  assert(wheel.turn(1, 0, 1000000, true).first == kScrollDetent);
  assert(wheel.turn(0, -1, 3000000, true).second == -kScrollDetent);

  WheelMotion slow;
  assert(spin(slow, 10, 200000) == 10 * kScrollDetent);

  WheelMotion careful;
  assert(spin(careful, 10, 100000) == 10 * kScrollDetent);

  WheelMotion quick;
  auto fast = spin(quick, 20, 10000);
  assert(fast > 3 * 20 * kScrollDetent && fast <= 4 * 20 * kScrollDetent);

  WheelMotion flat;
  assert(spin(flat, 20, 10000, false) == 20 * kScrollDetent);

  // A spin back the other way starts from a single detent's worth.
  WheelMotion back;
  spin(back, 20, 10000);
  assert(back.turn(-1, 0, 1200000, true).first == -kScrollDetent);
  assert(spin(back, 20, 10000, true, -1, 1210000) < -3 * 19 * kScrollDetent);
}
} // namespace

int main() {
  testCurve();
  testCurvesRise();
  testSpeedFromTimes();
  testSpeedRestarts();
  testFlat();
  testMouseAcceleration();
  testReportRate();
  testSpeedSetting();
  testResolution();
  testRemainder();
  testTouchpad();
  testWheel();
  return 0;
}
