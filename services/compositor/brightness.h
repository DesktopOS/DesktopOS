/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Brightness
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace desktop::compositor {

// How far one brightness key moves system.display.brightness, in percent.
inline constexpr double kBrightnessStep = 5;

// The brightness a brightness key moves `percent` to: the next multiple of the step above or below
// it, within 0 to 100. A brightness between steps, as typed into Settings, lands on a step rather
// than keeping its remainder. See services/windows.md.
inline double steppedBrightness(double percent, bool up) {
  // Within this of a step counts as on it, so a value saved as 29.999999 steps down to 25.
  constexpr double kSlack = 1e-6;
  auto steps = percent / kBrightnessStep;
  auto next = up ? std::floor(steps + kSlack) + 1 : std::ceil(steps - kSlack) - 1;
  return std::clamp(next * kBrightnessStep, 0.0, 100.0);
}

// A brightness percentage as Output.setBrightness's level, which the drivers make a duty cycle in
// proportion: the square of the percentage's share of 65535, bounded. The eye sees light as
// nearer the square root of its intensity, so squaring spaces the percentages about evenly to it,
// with fine steps near the floor, as ChromeOS's power manager maps them. A value that is not a
// number is the brightest.
inline uint16_t brightnessLevel(double percent) {
  if (!std::isfinite(percent)) {
    percent = 100;
  }
  auto share = std::clamp(percent, 0.0, 100.0) / 100.0;
  return static_cast<uint16_t>(std::lround(share * share * 0xffff));
}

// How the backlight moves to another brightness, in microseconds: the time between steps, how long
// a change of the brightness and brightening after a dim take, and how long dimming takes, slow
// enough to look like a warning.
inline constexpr uint64_t kBacklightStep = 8'333;
inline constexpr uint64_t kBacklightRamp = 100'000;
inline constexpr uint64_t kBacklightDimming = 600'000;

// What of the brightness set is left while the screen is dimmed before it blanks; see Idle::dimmed.
inline constexpr double kDimmedShare = 0.4;

// The percentage a level is, as brightnessLevel maps percentages to levels.
inline double brightnessPercent(uint16_t level) { return std::sqrt(level / 65535.0) * 100; }
} // namespace desktop::compositor
