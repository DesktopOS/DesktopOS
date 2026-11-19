/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How a display shows color
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstdio>
#include <display/edid.h>
#include <optional>
#include <string>
#include <string_view>

// A display's characterization: the primaries and white point the system takes it to show, and
// where they came from, a person's choice or its EDID. Header only, so the compositor, the
// `displays` command and host tests share the rules. See services/color-proposal.md,
// Characterizing a display.
namespace desktop::display::color {

// A point in the CIE 1931 xy chromaticity diagram.
struct Point {
  double x = 0;
  double y = 0;

  bool operator==(const Point &) const = default;
};

// A color space's three primaries and its white point.
struct Primaries {
  Point red;
  Point green;
  Point blue;
  Point white;

  bool operator==(const Primaries &) const = default;
};

// The standard spaces a display can be taken to show.
enum class Named { kSrgb, kDisplayP3, kAdobeRgb, kBt2020 };

// Their primaries, each with D65's white: IEC 61966-2-1's (which BT.709 shares), Display P3's
// (DCI-P3's primaries), Adobe RGB (1998)'s and BT.2020's.
inline constexpr Point kD65{0.3127, 0.3290};
inline constexpr Primaries kSrgb{{0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}, kD65};
inline constexpr Primaries kDisplayP3{{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}, kD65};
inline constexpr Primaries kAdobeRgb{{0.640, 0.330}, {0.210, 0.710}, {0.150, 0.060}, kD65};
inline constexpr Primaries kBt2020{{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, kD65};

constexpr const Primaries &primariesOf(Named named) {
  switch (named) {
  case Named::kSrgb:
    return kSrgb;
  case Named::kDisplayP3:
    return kDisplayP3;
  case Named::kAdobeRgb:
    return kAdobeRgb;
  case Named::kBt2020:
    return kBt2020;
  }
  return kSrgb;
}

// The name a person reads and system.display.displays' `color` uses.
constexpr std::string_view nameOf(Named named) {
  switch (named) {
  case Named::kSrgb:
    return "sRGB";
  case Named::kDisplayP3:
    return "Display P3";
  case Named::kAdobeRgb:
    return "Adobe RGB";
  case Named::kBt2020:
    return "BT.2020";
  }
  return "sRGB";
}

inline std::optional<Named> namedFrom(std::string_view name) {
  for (auto named : {Named::kSrgb, Named::kDisplayP3, Named::kAdobeRgb, Named::kBt2020}) {
    if (name == nameOf(named)) {
      return named;
    }
  }
  return std::nullopt;
}

// Where a display's characterization came from.
enum class Source {
  // Nothing describes the display, as for one without an EDID: it is taken as sRGB.
  kNothing,
  // A window on a host, as a virtual machine's display is, whose EDID describes no display: it
  // shows what the host makes of sRGB.
  kEmulated,
  // A standard space a person chose for it.
  kChosen,
  // Its EDID says its default color space is sRGB.
  kEdidSrgb,
  // Its EDID's primaries and white are each within kNearSrgb of sRGB's.
  kEdidNearSrgb,
  // Its EDID's primaries describe no display (see plausible()): it is taken as sRGB.
  kEdidUnusable,
  // Its EDID's own primaries.
  kEdid,
};

struct Characterization {
  Source source = Source::kNothing;
  // The standard space it is taken as, or none where it is its EDID's own primaries.
  std::optional<Named> named = Named::kSrgb;
  Primaries primaries = kSrgb;

  bool operator==(const Characterization &) const = default;
};

// How far apart in x or y an EDID's primaries and white may be from sRGB's and still be taken as
// sRGB: EDIDs round, and a display this close to sRGB is shown better by not converting at all.
inline constexpr double kNearSrgb = 0.03;
// How far from D65 in x or y a white may be and still be a display's: D50 and 9300 K are within
// it.
inline constexpr double kWhiteRange = 0.06;
// The least area in xy a display's gamut may have, about a tenth of sRGB's.
inline constexpr double kLeastArea = 0.01;

inline Point pointOf(EdidChromaticity point) { return {point.x / 1024.0, point.y / 1024.0}; }

inline Primaries primariesOf(const EdidColor &color) {
  return {pointOf(color.red), pointOf(color.green), pointOf(color.blue), pointOf(color.white)};
}

// Twice the signed area of the triangle a, b, c: positive when they run counterclockwise.
inline double turn(Point a, Point b, Point c) {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

inline bool near(Point a, Point b, double tolerance) {
  auto distance = [](double first, double second) {
    return first > second ? first - second : second - first;
  };
  return (distance(a.x, b.x) <= tolerance) && (distance(a.y, b.y) <= tolerance);
}

inline bool near(const Primaries &a, const Primaries &b, double tolerance) {
  return near(a.red, b.red, tolerance) && near(a.green, b.green, tolerance) &&
         near(a.blue, b.blue, tolerance) && near(a.white, b.white, tolerance);
}

// Whether primaries could be a display's: every point a real chromaticity, red the furthest right
// and green the highest, a triangle of some size around the white point, and a white near
// daylight's.
inline bool plausible(const Primaries &primaries) {
  for (auto point : {primaries.red, primaries.green, primaries.blue, primaries.white}) {
    if ((point.x <= 0) || (point.y <= 0) || (point.x + point.y >= 1)) {
      return false;
    }
  }
  const auto &[red, green, blue, white] = primaries;
  if ((red.x <= green.x) || (red.x <= blue.x) || (green.y <= red.y) || (green.y <= blue.y)) {
    return false;
  }
  // Red, green, blue run counterclockwise when red is right and green is above.
  if (turn(red, green, blue) / 2 < kLeastArea) {
    return false;
  }
  if ((turn(red, green, white) <= 0) || (turn(green, blue, white) <= 0) ||
      (turn(blue, red, white) <= 0)) {
    return false;
  }
  return near(white, kD65, kWhiteRange);
}

// What a display is taken to show: the space a person chose for it, or else sRGB for an emulated
// display, or else what its EDID says of its colors, or else sRGB. `edid` is null where the
// display gave no EDID.
inline Characterization characterize(const EdidColor *edid, bool emulated,
                                     std::optional<Named> chosen) {
  if (chosen) {
    return {Source::kChosen, *chosen, primariesOf(*chosen)};
  }
  if (emulated) {
    return {Source::kEmulated, Named::kSrgb, kSrgb};
  }
  if (!edid) {
    return {};
  }
  if (edid->srgbDefault) {
    return {Source::kEdidSrgb, Named::kSrgb, kSrgb};
  }
  auto primaries = primariesOf(*edid);
  if (near(primaries, kSrgb, kNearSrgb)) {
    return {Source::kEdidNearSrgb, Named::kSrgb, kSrgb};
  }
  if (!plausible(primaries)) {
    return {Source::kEdidUnusable, Named::kSrgb, kSrgb};
  }
  return {Source::kEdid, std::nullopt, primaries};
}

// The share of `of`'s gamut that `by`'s covers, from 0 to 1, by area in the CIE 1976 u'v' diagram,
// which is closer to how far apart colors look than xy is. Both must be plausible().
inline double coverage(const Primaries &by, const Primaries &of) {
  auto uv = [](Point point) {
    auto denominator = -2 * point.x + 12 * point.y + 3;
    return Point{4 * point.x / denominator, 9 * point.y / denominator};
  };
  // A triangle clipped by another keeps at most six corners; each of the three clips adds one.
  struct Polygon {
    std::array<Point, 9> points;
    size_t count = 0;
    void add(Point point) { points[count++] = point; }
  };
  auto area = [](const Polygon &polygon) {
    double twice = 0;
    for (size_t index = 0; index < polygon.count; ++index) {
      const auto &a = polygon.points[index];
      const auto &b = polygon.points[(index + 1) % polygon.count];
      twice += a.x * b.y - b.x * a.y;
    }
    return (twice < 0 ? -twice : twice) / 2;
  };

  std::array<Point, 3> clip{uv(by.red), uv(by.green), uv(by.blue)};
  auto sense = turn(clip[0], clip[1], clip[2]) < 0 ? -1.0 : 1.0;
  Polygon polygon;
  for (auto point : {of.red, of.green, of.blue}) {
    polygon.add(uv(point));
  }
  auto whole = area(polygon);
  if (whole <= 0) {
    return 0;
  }
  for (size_t edge = 0; (edge < 3) && polygon.count; ++edge) {
    auto a = clip[edge];
    auto b = clip[(edge + 1) % 3];
    auto side = [&](Point point) { return sense * turn(a, b, point); };
    Polygon kept;
    for (size_t index = 0; index < polygon.count; ++index) {
      auto current = polygon.points[index];
      auto previous = polygon.points[(index + polygon.count - 1) % polygon.count];
      auto currentSide = side(current);
      auto previousSide = side(previous);
      if ((currentSide >= 0) != (previousSide >= 0)) {
        auto t = previousSide / (previousSide - currentSide);
        kept.add(
            {previous.x + t * (current.x - previous.x), previous.y + t * (current.y - previous.y)});
      }
      if (currentSide >= 0) {
        kept.add(current);
      }
    }
    polygon = kept;
  }
  return polygon.count ? area(polygon) / whole : 0;
}

// What a characterization says, for a person: "sRGB, as its EDID says it shows by default", or its
// own primaries and white point.
inline std::string describe(const Characterization &color) {
  std::string named = color.named ? std::string(nameOf(*color.named)) : std::string();
  switch (color.source) {
  case Source::kNothing:
    return named + ", since nothing describes the display";
  case Source::kEmulated:
    return named + ", since the display is a window on the host";
  case Source::kChosen:
    return named + ", as chosen for it";
  case Source::kEdidSrgb:
    return named + ", as its EDID says it shows by default";
  case Source::kEdidNearSrgb:
    return named + ", since its EDID's primaries and white are within 0.03 of sRGB's";
  case Source::kEdidUnusable:
    return named + ", since its EDID's primaries describe no display";
  case Source::kEdid:
    break;
  }
  char text[160];
  const auto &[red, green, blue, white] = color.primaries;
  snprintf(text, sizeof(text),
           "its EDID's primaries: red %.3f %.3f, green %.3f %.3f, blue %.3f %.3f, white %.4f %.4f",
           red.x, red.y, green.x, green.y, blue.x, blue.y, white.x, white.y);
  return text;
}
} // namespace desktop::display::color
