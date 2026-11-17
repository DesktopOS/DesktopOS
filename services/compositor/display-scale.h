/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display scales
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <cmath>
#include <cstdint>
#include <optional>

// Which scale each display is drawn at, in 120ths of a logical unit. Pure, so it is tested on the
// build machine. See services/windows.md, Coordinates and scaling.
namespace desktop::compositor {

// The scales Settings offers for system.display.scale and system.display.monitors, from 100% to
// 400%, as display.json's presets list them.
inline constexpr uint32_t kOfferedScales[] = {120, 150, 180, 210, 240, 300, 360, 480};

// The pixel density a desktop monitor is drawn at 100% at: about 110 pixels per inch.
inline constexpr double kUnitDensity = 110.0;

// The scale a display's size gives: its pixels per inch along the diagonal over kUnitDensity,
// rounded to the nearest offered scale and never below 100%. A 27-inch 2560x1440 monitor (109 per
// inch) comes out at 100%, a 27-inch 3840x2160 one (163) at 150%. None when the EDID gives no
// size, as a projector's does not.
inline std::optional<uint32_t> scaleFromSize(uint32_t widthPixels, uint32_t heightPixels,
                                             uint32_t widthMillimeters,
                                             uint32_t heightMillimeters) {
  if (!widthPixels || !heightPixels || !widthMillimeters || !heightMillimeters) {
    return std::nullopt;
  }
  auto pixels = std::hypot(double(widthPixels), double(heightPixels));
  auto inches = std::hypot(double(widthMillimeters), double(heightMillimeters)) / 25.4;
  auto wanted = pixels / inches / kUnitDensity * 120.0;
  auto best = kOfferedScales[0];
  for (auto offered : kOfferedScales) {
    if (std::fabs(offered - wanted) < std::fabs(best - wanted)) {
      best = offered;
    }
  }
  return best;
}

// What decides a display's scale.
struct DisplayFacts {
  // Part of the machine, as a laptop's panel is, or else the first of its display engine's
  // outputs, which stands in for one: system.display.scale is its scale, since that is what a
  // person sets for the screen they use first.
  bool builtIn = false;
  bool first = false;
  // Its system.display.monitors scale, where a person has set one.
  std::optional<uint32_t> chosen;
  // What its EDID's size gives (scaleFromSize).
  std::optional<uint32_t> fromSize;
};

// The built-in display takes the system scale; any other display its own setting, then the first
// output the system scale, then what its size gives, then the system scale.
inline uint32_t displayScale(const DisplayFacts &facts, uint32_t system) {
  if (facts.builtIn) {
    return system;
  }
  if (facts.chosen) {
    return *facts.chosen;
  }
  if (facts.first || !facts.fromSize) {
    return system;
  }
  return *facts.fromSize;
}
} // namespace desktop::compositor
