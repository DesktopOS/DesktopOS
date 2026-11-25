/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pointer acceleration
 *   Desktop Compositor
 **********************************************************/
#include "pointer-acceleration.h"

#include <cmath>

namespace desktop::compositor {
namespace {
// A pointer's speed is measured over about this much of its latest movement, four or five of a
// touchpad's 7.1 ms frames or a 125 Hz mouse's reports, and a gap longer than the pause means it
// stopped.
constexpr uint64_t kPointerWindow = uint64_t{30} * 1000;
constexpr uint64_t kPointerPause = uint64_t{50} * 1000;

// A wheel's detents are further apart, a quarter of a second at four a second, so its rate is
// measured over longer.
constexpr uint64_t kWheelWindow = uint64_t{150} * 1000;
constexpr uint64_t kWheelPause = uint64_t{250} * 1000;

constexpr double kMillimetersPerInch = 25.4;
} // namespace

double gainAt(std::span<const GainPoint> curve, double speed) {
  if (curve.empty()) {
    return 1.0;
  }
  if (speed <= curve.front().speed) {
    return curve.front().gain;
  }
  for (size_t i = 1; i < curve.size(); ++i) {
    const auto &low = curve[i - 1];
    const auto &high = curve[i];
    if (speed < high.speed) {
      return low.gain + (high.gain - low.gain) * (speed - low.speed) / (high.speed - low.speed);
    }
  }
  return curve.back().gain;
}

double SpeedTracker::add(double dx, double dy, uint64_t time) {
  if (!samples_.empty()) {
    double sumX = 0;
    double sumY = 0;
    for (const auto &sample : samples_) {
      sumX += sample.dx;
      sumY += sample.dy;
    }
    auto last = samples_.back().time;
    if ((time < last) || (time - last > pause_) || (dx * sumX + dy * sumY < 0)) {
      reset();
    }
  }

  samples_.push_back({time, dx, dy});

  // The first sample kept is where the measurement starts, the latest at least `window` old: its
  // own movement happened before its time, so only the ones after it count.
  while ((samples_.size() > 2) && (time - samples_[1].time >= window_)) {
    samples_.erase(samples_.begin());
  }
  if (samples_.size() < 2) {
    speed_ = 0;
    return speed_;
  }

  auto span = time - samples_.front().time;
  if (!span) {
    return speed_;
  }

  // The distance between the ends rather than the path, so a finger's jitter does not add to it.
  double x = 0;
  double y = 0;
  for (size_t i = 1; i < samples_.size(); ++i) {
    x += samples_[i].dx;
    y += samples_[i].dy;
  }
  speed_ = std::hypot(x, y) / (static_cast<double>(span) / 1e6);
  return speed_;
}

void SpeedTracker::reset() {
  samples_.clear();
  speed_ = 0;
}

MotionProfile mouseProfile(double countsPerInch) {
  if (!(countsPerInch > 0)) {
    countsPerInch = kNominalCountsPerInch;
  }
  return {.unitsPerMillimeter = countsPerInch / kMillimetersPerInch,
          .pixelsPerUnit = 1.0,
          .flatGain = 1.0,
          .curve = kMouseCurve};
}

MotionProfile stickProfile() {
  return {.unitsPerMillimeter = kStickCountsPerMillimeter,
          .pixelsPerUnit = 1.0,
          .flatGain = 1.0,
          .curve = kMouseCurve};
}

MotionProfile touchpadProfile() {
  return {
      .unitsPerMillimeter = 1.0, .pixelsPerUnit = 4.0, .flatGain = 2.0, .curve = kTouchpadCurve};
}

PointerMotion::PointerMotion(const MotionProfile &profile)
    : profile_(profile), tracker_(kPointerWindow, kPointerPause) {}

std::pair<int32_t, int32_t> PointerMotion::move(double dx, double dy, uint64_t time,
                                                const MotionSettings &settings) {
  auto speed = tracker_.add(dx, dy, time) / profile_.unitsPerMillimeter;
  auto gain = settings.acceleration ? gainAt(profile_.curve, speed) : profile_.flatGain;
  auto factor = gain * profile_.pixelsPerUnit * settings.speed * settings.scale;

  remainderX_ += dx * factor;
  remainderY_ += dy * factor;
  auto x = static_cast<int32_t>(remainderX_);
  auto y = static_cast<int32_t>(remainderY_);
  remainderX_ -= x;
  remainderY_ -= y;
  return {x, y};
}

void PointerMotion::reset() {
  tracker_.reset();
  remainderX_ = 0;
  remainderY_ = 0;
}

WheelMotion::WheelMotion()
    : vertical_{SpeedTracker(kWheelWindow, kWheelPause)},
      horizontal_{SpeedTracker(kWheelWindow, kWheelPause)} {}

std::pair<int32_t, int32_t> WheelMotion::turn(int32_t vertical, int32_t horizontal, uint64_t time,
                                              bool acceleration) {
  return {turn(vertical_, vertical, time, acceleration),
          turn(horizontal_, horizontal, time, acceleration)};
}

int32_t WheelMotion::turn(Axis &axis, int32_t detents, uint64_t time, bool acceleration) {
  if (!detents) {
    return 0;
  }
  if (!acceleration) {
    axis.tracker.reset();
    axis.remainder = 0;
    return detents * kScrollDetent;
  }

  // A turn the other way starts afresh, so no fraction of the last one carries against it.
  if ((detents > 0) != (axis.remainder > 0)) {
    axis.remainder = 0;
  }

  auto rate = axis.tracker.add(0, detents, time);
  axis.remainder += detents * kScrollDetent * gainAt(kWheelCurve, rate);
  auto whole = static_cast<int32_t>(axis.remainder);
  axis.remainder -= whole;
  return whole;
}

void WheelMotion::reset() {
  vertical_.tracker.reset();
  vertical_.remainder = 0;
  horizontal_.tracker.reset();
  horizontal_.remainder = 0;
}
} // namespace desktop::compositor
