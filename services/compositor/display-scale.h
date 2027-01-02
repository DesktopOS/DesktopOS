/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display scales
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <span>
#include <vector>
#include <window/geometry.h>

// Which scale each display is drawn at, in 120ths of a logical unit, and which of its modes it is
// lit at. Pure, so it is tested on the build machine. See services/windows.md, Coordinates and
// scaling, and Displays.
namespace desktop::compositor {

// The scales offered for a display, in 120ths: from 100% to 400%, and of those, the ones whose
// logical units meet whole pixels at least every kAlignedEvery units. A scale of p/q in lowest
// terms meets them every q units, and between those points edges a unit apart round differently,
// so 150% (3/2) and 160% (8/5) are offered and 106 2/3% (16/15) is not.
inline constexpr uint32_t kFewestScale = 120;
inline constexpr uint32_t kMostScale = 480;
inline constexpr uint32_t kAlignedEvery = 5;

// The scales worth offering a display of `width` x `height` pixels, in 120ths, smallest first:
// those above that also make its logical size whole units both ways, so no pixels are left past
// its last unit. 100% always is, and only 100% and 200% may be, as for 1366x768; none for a
// display with no size. Of a display with a camera, `besideCamera`, only the width has to be whole:
// the rows the camera adds to an ordinary panel leave few scales that divide its height. See
// services/windows.md, Coordinates and scaling.
inline std::vector<uint32_t> offeredScales(uint32_t width, uint32_t height,
                                           bool besideCamera = false) {
  std::vector<uint32_t> offered;
  if (!width || !height) {
    return offered;
  }
  for (auto scale = kFewestScale; scale <= kMostScale; ++scale) {
    auto every = window::kUnitScale / std::gcd(scale, window::kUnitScale);
    auto whole = [scale](uint32_t pixels) {
      return (static_cast<uint64_t>(pixels) * window::kUnitScale) % scale == 0;
    };
    if (every <= kAlignedEvery && whole(width) && (besideCamera || whole(height))) {
      offered.push_back(scale);
    }
  }
  return offered;
}

// The density, in logical units per inch, a display's size aims its scale for: a monitor's at
// about a 27-inch 2560x1440 one's at 100%, and a built-in panel's finer, since it is seen from
// nearer.
inline constexpr double kExternalDensity = 109.0;
inline constexpr double kBuiltInDensity = 127.0;

// A display's pixels per inch along its diagonal, from its size in pixels and in millimeters as its
// EDID gives them. None where it gives no size, as a projector's does not.
inline std::optional<double> pixelsPerInch(uint32_t widthPixels, uint32_t heightPixels,
                                           uint32_t widthMillimeters, uint32_t heightMillimeters) {
  if (!widthPixels || !heightPixels || !widthMillimeters || !heightMillimeters) {
    return std::nullopt;
  }
  auto pixels = std::hypot(double(widthPixels), double(heightPixels));
  auto inches = std::hypot(double(widthMillimeters), double(heightMillimeters)) / 25.4;
  return pixels / inches;
}

// The scale a display's size gives: of the scales offered it, the one that brings its logical
// units per inch nearest kBuiltInDensity for a built-in panel and kExternalDensity for any other,
// the smaller where two are as near. A 27-inch 2560x1440 monitor (109 pixels per inch) comes out
// at 100%, a 27-inch 3840x2160 one (163) at 150%, and a 16-inch 3456x2234 panel (254) at 200%.
// None when the EDID gives no size.
inline std::optional<uint32_t> scaleFromSize(uint32_t widthPixels, uint32_t heightPixels,
                                             uint32_t widthMillimeters, uint32_t heightMillimeters,
                                             bool builtIn, bool besideCamera = false) {
  auto density = pixelsPerInch(widthPixels, heightPixels, widthMillimeters, heightMillimeters);
  if (!density) {
    return std::nullopt;
  }
  auto wanted = builtIn ? kBuiltInDensity : kExternalDensity;
  auto away = [&](uint32_t scale) {
    return std::fabs(*density * window::kUnitScale / scale - wanted);
  };
  auto best = kFewestScale;
  for (auto offered : offeredScales(widthPixels, heightPixels, besideCamera)) {
    if (away(offered) < away(best)) {
      best = offered;
    }
  }
  return best;
}

// The logical units, along the longer side and the shorter, a display of unknown size is left when
// it is drawn above 100%.
inline constexpr uint32_t kRoomLong = 1280;
inline constexpr uint32_t kRoomShort = 800;

// The scale of a display whose size is not known, from its pixels alone: `wanted`,
// system.display.scale, unless that is above 100% and leaves fewer logical units than those, and
// then 100%. At 200%, 2560x1600 is drawn at 200%, and 1920x1080 and 1280x800 at 100%. `wanted` for
// a display with no pixels yet.
inline uint32_t scaleFromPixels(uint32_t widthPixels, uint32_t heightPixels, uint32_t wanted) {
  if (!widthPixels || !heightPixels || (wanted <= kFewestScale)) {
    return wanted;
  }
  auto [shorter, longer] = std::minmax(widthPixels, heightPixels);
  auto fits = [wanted](uint32_t pixels, uint32_t units) {
    return uint64_t{pixels} * window::kUnitScale >= uint64_t{units} * wanted;
  };
  return (fits(longer, kRoomLong) && fits(shorter, kRoomShort)) ? wanted : kFewestScale;
}

// What decides a display's scale.
struct DisplayFacts {
  // Its system.display.displays scale, where a person has set one.
  std::optional<uint32_t> chosen;
  // What its size gives, where that is known (scaleFromSize).
  std::optional<uint32_t> fromSize;
  // What its pixels give (scaleFromPixels).
  uint32_t fromPixels = kFewestScale;
};

// A display takes its own setting, then what its size gives, then what its pixels give.
inline uint32_t displayScale(const DisplayFacts &facts) {
  if (facts.chosen) {
    return *facts.chosen;
  }
  return facts.fromSize ? *facts.fromSize : facts.fromPixels;
}

// A mode a display offers, as Display.outputs lists it. Whether its color is subsampled describes
// it, and does not tell it from another of the same size and refresh rate. Its minimum refresh rate
// is the variable refresh the mode offers, or that an output is lit with, zero for fixed refresh;
// it tells modes apart, so an output lit at fixed refresh is not at the mode that offers variable
// refresh, and is given it. HDR likewise is what the mode offers, or what an output is lit in.
struct DisplayMode {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t refreshMillihertz = 0;
  bool subsampled = false;
  uint32_t minimumRefreshMillihertz = 0;
  bool hdr = false;
  bool operator==(const DisplayMode &other) const {
    return (width == other.width) && (height == other.height) &&
           (refreshMillihertz == other.refreshMillihertz) &&
           (minimumRefreshMillihertz == other.minimumRefreshMillihertz) && (hdr == other.hdr);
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

// What a person chose of a display's HDR in system.display.displays: whether it is used, and the
// light of ordinary white in it, in cd/m², where they chose either.
struct ChosenHdr {
  std::optional<bool> on;
  std::optional<double> white;
};

// The mode a display is lit at, as an output is asked for it: modeFor's, with variable refresh and
// in HDR where it offers them and `variable` and `hdr` ask for them.
inline std::optional<DisplayMode> lightingFor(std::span<const DisplayMode> offered,
                                              const std::optional<ChosenMode> &chosen,
                                              bool variable, bool hdr) {
  auto index = modeFor(offered, chosen);
  if (!index) {
    return std::nullopt;
  }
  auto mode = offered[*index];
  if (!variable) {
    mode.minimumRefreshMillihertz = 0;
  }
  mode.hdr = mode.hdr && hdr;
  return mode;
}

// The mode of `offered` an output is lit at, with all it offers there, whether or not the output is
// lit with it. None where the display does not offer that mode.
inline std::optional<DisplayMode> offeredAt(std::span<const DisplayMode> offered,
                                            const DisplayMode &lit) {
  for (const auto &mode : offered) {
    if ((mode.width == lit.width) && (mode.height == lit.height) &&
        (mode.refreshMillihertz == lit.refreshMillihertz)) {
      return mode;
    }
  }
  return std::nullopt;
}
} // namespace desktop::compositor
