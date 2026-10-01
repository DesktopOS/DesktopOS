/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The brightness setting as a backlight level
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace desktop::display {

// system.display.brightness, a percentage, as Display.setBrightness's level: a share of 65535,
// bounded. The compositor applies the setting this way, and the shell previews a slider's value
// with it, so both land on the same level. See services/windows.md.
inline uint16_t brightnessLevel(double percent) {
  if (!std::isfinite(percent)) {
    percent = 100;
  }
  auto share = std::clamp(percent, 0.0, 100.0) / 100.0;
  return static_cast<uint16_t>(std::lround(share * 0xffff));
}
} // namespace desktop::display
