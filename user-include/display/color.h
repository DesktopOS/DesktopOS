/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How a display shows color
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <display/edid.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A display's characterization: the primaries and white point the system takes it to show, and
// where they came from, a person's choice or its EDID. Header only, so the compositor, the
// `displays` command and host tests share the rules. See services/color.md,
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

// A 3x3 matrix, row by row, taking a column of three values to another.
struct Matrix {
  std::array<std::array<double, 3>, 3> rows{};

  static constexpr Matrix identity() { return {{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}}; }

  bool operator==(const Matrix &) const = default;

  Matrix operator*(const Matrix &other) const {
    Matrix product;
    for (size_t row = 0; row < 3; ++row) {
      for (size_t column = 0; column < 3; ++column) {
        for (size_t at = 0; at < 3; ++at) {
          product.rows[row][column] += rows[row][at] * other.rows[at][column];
        }
      }
    }
    return product;
  }

  std::array<double, 3> operator*(const std::array<double, 3> &column) const {
    std::array<double, 3> product{};
    for (size_t row = 0; row < 3; ++row) {
      for (size_t at = 0; at < 3; ++at) {
        product[row] += rows[row][at] * column[at];
      }
    }
    return product;
  }

  // The inverse, or none for a matrix with none.
  std::optional<Matrix> inverse() const {
    const auto &m = rows;
    auto cofactor = [&](size_t row, size_t column) {
      auto r0 = (row + 1) % 3, r1 = (row + 2) % 3, c0 = (column + 1) % 3, c1 = (column + 2) % 3;
      return m[r0][c0] * m[r1][c1] - m[r0][c1] * m[r1][c0];
    };
    auto determinant =
        m[0][0] * cofactor(0, 0) + m[0][1] * cofactor(0, 1) + m[0][2] * cofactor(0, 2);
    if ((determinant > -1e-12) && (determinant < 1e-12)) {
      return std::nullopt;
    }
    Matrix inverted;
    for (size_t row = 0; row < 3; ++row) {
      for (size_t column = 0; column < 3; ++column) {
        inverted.rows[row][column] = cofactor(column, row) / determinant;
      }
    }
    return inverted;
  }
};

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
  // An ICC profile a person chose for it, which measured it.
  kProfile,
};

struct Characterization {
  Source source = Source::kNothing;
  // The standard space it is taken as, or none where it is its EDID's own primaries or a profile.
  std::optional<Named> named = Named::kSrgb;
  // Its primaries and white point. A profile's are made from its matrix, adapted back to D65.
  Primaries primaries = kSrgb;

  // For a profile: its file's name, its matrix from linear RGB to XYZ adapted to D50, which the
  // conversion uses rather than the primaries, and what encodes linear values for the display, its
  // response inverted and its calibration curves after: red's, then green's, then blue's, each
  // `kCurvePoints` 16-bit fractions of one at evenly spaced values.
  std::string profile;
  std::optional<Matrix> toXyzD50;
  std::shared_ptr<const std::vector<uint16_t>> curve;
  // Whether skcms approximated the profile as a matrix and curves, and whether it carried
  // calibration curves.
  bool approximated = false;
  bool calibrated = false;

  bool operator==(const Characterization &) const = default;
};

// As many as ColorCurve's table takes, since a display's response is steepest at black: with 1024,
// a gamma of 2.2 is three of 255 levels too dark there.
inline constexpr size_t kCurvePoints = 4096;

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
  // A real chromaticity has no negative z: x and y sum to one at most, as Display P3's and
  // BT.2020's reds do exactly.
  for (auto point : {primaries.red, primaries.green, primaries.blue, primaries.white}) {
    if ((point.x <= 0) || (point.y <= 0) || (point.x + point.y > 1 + 1e-9)) {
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

// A chromaticity in the CIE 1976 u'v' diagram, which is closer to how far apart colors look than
// xy is.
inline Point uvOf(Point point) {
  auto denominator = -2 * point.x + 12 * point.y + 3;
  return Point{4 * point.x / denominator, 9 * point.y / denominator};
}

// The area of primaries' gamut in u'v'.
inline double areaOf(const Primaries &primaries) {
  auto twice = turn(uvOf(primaries.red), uvOf(primaries.green), uvOf(primaries.blue));
  return (twice < 0 ? -twice : twice) / 2;
}

// The share of `of`'s gamut that `by`'s covers, from 0 to 1, by area in u'v'. Both must be
// plausible().
inline double coverage(const Primaries &by, const Primaries &of) {
  auto uv = uvOf;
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

// Whether a display shows meaningfully more than sRGB: nearly all of it, and a gamut at least a
// tenth larger in u'v'. Such a display composes in its own primaries where its display engine
// converts for it (services/color.md, Composition).
inline bool wide(const Characterization &color) {
  if ((color.primaries == kSrgb) && !color.toXyzD50) {
    return false;
  }
  return (coverage(color.primaries, kSrgb) >= 0.97) &&
         (areaOf(color.primaries) >= 1.1 * areaOf(kSrgb));
}

// CIE XYZ of a chromaticity at a luminance of one.
inline std::array<double, 3> xyzOf(Point point) {
  return {point.x / point.y, 1.0, (1 - point.x - point.y) / point.y};
}

// Linear RGB in `primaries` to CIE XYZ, its white at a luminance of one, or none for primaries
// whose matrix has no inverse. See Lindbloom's "RGB/XYZ Matrices".
inline std::optional<Matrix> toXyz(const Primaries &primaries) {
  auto red = xyzOf(primaries.red), green = xyzOf(primaries.green), blue = xyzOf(primaries.blue);
  Matrix columns{
      {{{red[0], green[0], blue[0]}, {red[1], green[1], blue[1]}, {red[2], green[2], blue[2]}}}};
  auto inverted = columns.inverse();
  if (!inverted) {
    return std::nullopt;
  }
  auto scale = *inverted * xyzOf(primaries.white);
  Matrix matrix;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      matrix.rows[row][column] = columns.rows[row][column] * scale[column];
    }
  }
  return matrix;
}

// The same, its white adapted to D50 with the Bradford transform as ICC profiles are
// (skcms_PrimariesToXYZD50 does the same). See Lindbloom's "Chromatic Adaptation".
inline std::optional<Matrix> toXyzD50(const Primaries &primaries) {
  auto matrix = toXyz(primaries);
  if (!matrix) {
    return std::nullopt;
  }
  constexpr Matrix kBradford{
      {{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}}};
  // The ICC profile connection space's illuminant.
  constexpr std::array<double, 3> kD50{0.9642, 1.0, 0.8249};
  auto fromCone = kBradford.inverse().value();
  auto source = kBradford * xyzOf(primaries.white);
  auto destination = kBradford * kD50;
  Matrix gain;
  for (size_t at = 0; at < 3; ++at) {
    gain.rows[at][at] = destination[at] / source[at];
  }
  return fromCone * gain * kBradford * *matrix;
}

// Linear RGB in `from` to linear RGB in `to`, keeping white white: the conversion a relative
// colorimetric rendering makes, each white adapted to D50 between them. None if either set of
// primaries has no matrix.
inline std::optional<Matrix> conversion(const Primaries &from, const Primaries &to) {
  auto source = toXyzD50(from);
  auto destination = toXyzD50(to);
  if (!source || !destination) {
    return std::nullopt;
  }
  auto back = destination->inverse();
  if (!back) {
    return std::nullopt;
  }
  return *back * *source;
}

// The same to a display as characterized: through a profile's own matrix where it has one.
inline std::optional<Matrix> conversion(const Primaries &from, const Characterization &to) {
  if (!to.toXyzD50) {
    return conversion(from, to.primaries);
  }
  auto source = toXyzD50(from);
  auto back = to.toXyzD50->inverse();
  if (!source || !back) {
    return std::nullopt;
  }
  return *back * *source;
}

// The chromaticity of an XYZ.
inline Point pointOfXyz(const std::array<double, 3> &xyz) {
  auto sum = xyz[0] + xyz[1] + xyz[2];
  return sum > 0 ? Point{xyz[0] / sum, xyz[1] / sum} : Point{};
}

// The primaries of a matrix to XYZ adapted to D50, adapted back to D65 with the Bradford
// transform: what a profile's white was adapted from is not kept in it, and a display's is near
// D65.
inline Primaries primariesOfD50(const Matrix &toXyzD50) {
  constexpr Matrix kBradford{
      {{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}}};
  constexpr std::array<double, 3> kD50{0.9642, 1.0, 0.8249};
  auto cone = kBradford * kD50;
  auto target = kBradford * xyzOf(kD65);
  Matrix gain;
  for (size_t at = 0; at < 3; ++at) {
    gain.rows[at][at] = target[at] / cone[at];
  }
  auto adapt = kBradford.inverse().value() * gain * kBradford;
  auto column = [&](size_t index) {
    return adapt * std::array<double, 3>{toXyzD50.rows[0][index], toXyzD50.rows[1][index],
                                         toXyzD50.rows[2][index]};
  };
  return {pointOfXyz(column(0)), pointOfXyz(column(1)), pointOfXyz(column(2)), kD65};
}

// The chromaticity of a black body at `kelvin`, from 1667 to 25000 K, by Kim et al.'s cubic fit to
// the Planckian locus ("Design of Advanced Color Temperature Control System for HDTV
// Applications", 2002). Outside that range it is the nearest end's.
inline Point planckian(double kelvin) {
  auto t = kelvin < 1667 ? 1667.0 : (kelvin > 25000 ? 25000.0 : kelvin);
  auto t2 = t * t, t3 = t2 * t;
  auto x = t <= 4000 ? -0.2661239e9 / t3 - 0.2343589e6 / t2 + 0.8776956e3 / t + 0.179910
                     : -3.0258469e9 / t3 + 2.1070379e6 / t2 + 0.2226347e3 / t + 0.240390;
  auto x2 = x * x, x3 = x2 * x;
  auto y = t <= 2222   ? -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683
           : t <= 4000 ? -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867
                       : 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
  return {x, y};
}

// The color temperature at which the night light changes nothing.
inline constexpr double kNeutralKelvin = 6500;

// What each of a display's linear red, green and blue is multiplied by to shift its white to a
// black body at `kelvin`, relative to one at kNeutralKelvin, so that temperature gives ones. The
// largest is one: the light is made warmer by taking away, never by adding. A black body redder
// than the display's primaries reach takes a channel to zero rather than below. Ones for primaries
// with no matrix.
inline std::array<double, 3> nightGains(const Primaries &primaries, double kelvin) {
  auto matrix = toXyz(primaries);
  auto back = matrix ? matrix->inverse() : std::nullopt;
  if (!back) {
    return {1, 1, 1};
  }
  auto warm = *back * xyzOf(planckian(kelvin));
  auto neutral = *back * xyzOf(planckian(kNeutralKelvin));
  std::array<double, 3> gains{};
  double largest = 0;
  for (size_t at = 0; at < 3; ++at) {
    gains[at] = neutral[at] > 0 ? warm[at] / neutral[at] : 1;
    largest = gains[at] > largest ? gains[at] : largest;
  }
  for (auto &gain : gains) {
    gain = largest > 0 ? (gain > 0 ? gain / largest : 0) : 1;
  }
  return gains;
}

// sRGB's transfer function (IEC 61966-2-1), carried on past one: a value decoded to linear light,
// and linear light encoded.
inline double srgbDecode(double value) {
  return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}
inline double srgbEncode(double light) {
  return light <= 0.0031308 ? light * 12.92 : 1.055 * std::pow(light, 1 / 2.4) - 0.055;
}

// SMPTE ST 2084's transfer function (PQ): a light in cd/m², up to 10000, encoded from 0 to 1, and
// decoded.
inline double pqEncode(double light) {
  auto power = std::pow(std::clamp(light / 10000, 0.0, 1.0), 2610.0 / 16384);
  return std::pow((3424.0 / 4096 + 2413.0 / 128 * power) / (1 + 2392.0 / 128 * power), 2523.0 / 32);
}
inline double pqDecode(double code) {
  auto power = std::pow(std::clamp(code, 0.0, 1.0), 32 / 2523.0);
  return 10000 *
         std::pow(std::max(power - 3424.0 / 4096, 0.0) / (2413.0 / 128 - 2392.0 / 128 * power),
                  16384 / 2610.0);
}

// The light an HDR display gives ordinary white unless a person says otherwise, as ITU-R BT.2408
// has it, and the brightest a display is taken to reach where its EDID does not say, which most
// content is mastered to, both in cd/m².
inline constexpr double kOrdinaryWhite = 203;
inline constexpr double kUsualPeak = 1000;

// What a display that takes HDR is sent and told to expect: colors within `primaries`, no brighter
// than `peak` and no darker than `black`, in cd/m².
struct HdrDisplay {
  Primaries primaries = kDisplayP3;
  double peak = kUsualPeak;
  double black = 0;

  bool operator==(const HdrDisplay &) const = default;
};

// It from an EDID, or nothing for a display that does not say it takes PQ (its CTA-861 HDR static
// metadata block) and RGB in BT.2020 (its colorimetry block). The primaries are the display's own
// where its EDID gives a wide gamut, and otherwise Display P3's, which most HDR content stays
// within, since a television's EDID may give BT.709's whatever it shows. The peak is what the EDID
// would like content to reach, or kUsualPeak where it does not say.
inline std::optional<HdrDisplay> hdrOf(const EdidColor &color) {
  if (!(color.hdrTransfers & edid::kHdrPq) || !(color.colorimetry & edid::kColorimetryBt2020Rgb)) {
    return std::nullopt;
  }
  HdrDisplay display;
  if (auto own = characterize(&color, false, std::nullopt); wide(own)) {
    display.primaries = own.primaries;
  }
  // CTA-861.3 has a code of zero say nothing.
  if (color.maxLuminanceCode.value_or(0)) {
    display.peak = color.maxLuminance();
    display.black = color.minLuminance();
  }
  return display;
}

// The range an output shows in HDR, in cd/m²: ordinary white, and the brightest anything gets.
struct HdrRange {
  double white = kOrdinaryWhite;
  double peak = kUsualPeak;

  // How many times brighter than ordinary white the brightest is.
  double headroom() const { return peak / white; }

  bool operator==(const HdrRange &) const = default;
};

// The range of a display lit in HDR, its ordinary white at `white` or at its brightest if that is
// less.
inline HdrRange rangeOf(const HdrDisplay &display, double white) {
  return {std::min(white, display.peak), display.peak};
}

// An output in HDR composes values from 0 to 1 on sRGB's curve carried on to `headroom` times
// ordinary white, all scaled so that this is one: ordinary windows' values are what they are on
// another output divided by a constant, so they blend to the same colors, and what is brighter has
// room above them. This is that constant, and the light a value stands for as a share of the
// brightest. See services/color.md, HDR displays.
inline double headroomScale(double headroom) { return srgbEncode(headroom); }
inline double headroomDecode(double value, double headroom) {
  return srgbDecode(value * headroomScale(headroom)) / headroom;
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
  case Source::kProfile:
    return "the profile " + color.profile + (color.approximated ? ", approximated" : "") +
           (color.calibrated ? ", with its calibration curves" : "");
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
