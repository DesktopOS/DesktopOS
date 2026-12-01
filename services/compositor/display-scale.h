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
#include <cstdlib>
#include <optional>
#include <span>

// Which scale each display is drawn at, in 120ths of a logical unit, and which of its modes it is
// lit at. Pure, so it is tested on the build machine. See services/windows.md, Coordinates and
// scaling, and Displays.
namespace desktop::compositor {

// The scales Settings offers for a display's scale (system.display.displays), from 100% to 400%,
// as display.json's presets list them.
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
  // Its system.display.displays scale, where a person has set one.
  std::optional<uint32_t> chosen;
  // What its EDID's size gives (scaleFromSize).
  std::optional<uint32_t> fromSize;
};

// A display takes its own setting, then what its size gives, then `fallback`, system.display.scale,
// as a display without an EDID does.
inline uint32_t displayScale(const DisplayFacts &facts, uint32_t fallback) {
  if (facts.chosen) {
    return *facts.chosen;
  }
  return facts.fromSize ? *facts.fromSize : fallback;
}
// A mode a display offers, as Display.outputs lists it. Whether its color is subsampled describes
// it, and does not tell it from another of the same size and refresh rate. Its minimum refresh rate
// is the variable refresh the mode offers, or that an output is lit with, zero for fixed refresh;
// it tells modes apart, so an output lit at fixed refresh is not at the mode that offers variable
// refresh, and is lit again with it.
struct DisplayMode {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t refreshMillihertz = 0;
  bool subsampled = false;
  uint32_t minimumRefreshMillihertz = 0;
  bool operator==(const DisplayMode &other) const {
    return (width == other.width) && (height == other.height) &&
           (refreshMillihertz == other.refreshMillihertz) &&
           (minimumRefreshMillihertz == other.minimumRefreshMillihertz);
  }
};

// A display's mode a person chose (system.display.displays): its size, and its refresh rate where
// they named one.
struct ChosenMode {
  uint32_t width = 0;
  uint32_t height = 0;
  std::optional<uint32_t> refreshMillihertz;
};

// Which of `offered`, a display's modes with its preferred first, it is lit at: the one `chosen`
// names, of its size and the refresh rate nearest the one chosen; or else the preferred mode.
// None where it offers no mode.
inline std::optional<size_t> modeFor(std::span<const DisplayMode> offered,
                                     const std::optional<ChosenMode> &chosen) {
  if (offered.empty()) {
    return std::nullopt;
  }
  std::optional<size_t> best;
  for (size_t index = 0; chosen && index < offered.size(); ++index) {
    const auto &mode = offered[index];
    if ((mode.width != chosen->width) || (mode.height != chosen->height)) {
      continue;
    }
    auto distance = [&chosen](const DisplayMode &each) {
      auto wanted = static_cast<int64_t>(chosen->refreshMillihertz.value_or(0));
      return chosen->refreshMillihertz
                 ? std::llabs(static_cast<int64_t>(each.refreshMillihertz) - wanted)
                 : 0;
    };
    if (!best || (distance(mode) < distance(offered[*best]))) {
      best = index;
    }
  }
  return best ? best : std::optional<size_t>(0);
}
} // namespace desktop::compositor
