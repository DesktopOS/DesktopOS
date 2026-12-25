/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display color blocks
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <display/color.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// What a pipe's DPP color blocks hold for Output.setColor: its degamma, gamut remap and regamma,
// as Linux's dcn10_dpp_cm.c programs them. Arithmetic only, so it is tested on the build machine.
// See Color in the README and services/color.md, The display engine.
namespace desktop::amdgpu {

// CM_DGAM_CONTROL's and CM_RGAM_CONTROL's LUT_MODE: the stage bypassed, or sRGB's curve from the
// block's ROM, decoding in the degamma and encoding in the regamma (dpp1_set_degamma's
// IPP_DEGAMMA_MODE_HW_sRGB, dpp1_cm_set_regamma_pwl's OPP_REGAMMA_SRGB).
inline constexpr uint32_t kCmCurveMask = 0x00000007;
inline constexpr uint32_t kCmCurveBypass = 0;
inline constexpr uint32_t kCmCurveSrgb = 1;
// Either's LUT_MODE for the stage's two RAMs, A and B (dpp1_cm_set_regamma_pwl's OPP_REGAMMA_USER
// and dpp1_degamma_ram_select): a new table is written into the one not in use and then switched
// to.
inline constexpr uint32_t kCmCurveRamA = 3;
inline constexpr uint32_t kCmCurveRamB = 4;
// CM_GAMUT_REMAP_CONTROL's mode: bypassed, or the CM_GAMUT_REMAP_C11_C12 to C33_C34 coefficients
// (program_gamut_remap's GAMUT_REMAP_COEFF). The COMA and COMB sets, modes 2 and 3, are left to the
// output matrix.
inline constexpr uint32_t kGamutRemapMask = 0x00000003;
inline constexpr uint32_t kGamutRemapBypass = 0;
inline constexpr uint32_t kGamutRemapCoefficients = 1;
// CM_CONTROL's CM_BYPASS_EN, which bypasses every color block at once.
inline constexpr uint32_t kCmBypassEnable = 0x00000001;

// The largest a coefficient may be, short of 4: S2.13 has two integer bits and thirteen fraction
// bits besides its sign.
inline constexpr double kCoefficientLimit = 4.0;

// A coefficient in S2.13, two's complement in 16 bits, rounded to the nearest 1/8192, as
// convert_float_matrix gives the gamut remap; values at or past ±4 are held to the nearest end.
inline uint16_t s2d13(double value) {
  constexpr int32_t kLeast = -0x8000, kMost = 0x7fff;
  auto scaled = value * 8192.0;
  int32_t steps = scaled <= kLeast ? kLeast
                  : scaled >= kMost
                      ? kMost
                      : static_cast<int32_t>(scaled < 0 ? scaled - 0.5 : scaled + 0.5);
  return static_cast<uint16_t>(steps & 0xffff);
}

// A value in one of the color blocks' floating point formats, as convert_to_custom_float_format
// gives it: `mantissaBits` of fraction, then `exponentBits` of exponent biased by half its range
// less one, then a sign bit if `sign`. The fraction is truncated; a value too small for the
// exponent is zero, and a negative one is its magnitude where there is no sign.
inline uint32_t customFloat(double value, unsigned exponentBits, unsigned mantissaBits, bool sign) {
  if (!(value == value) || (value == 0)) {
    return 0;
  }
  auto negative = value < 0;
  if (negative) {
    value = -value;
  }
  auto bias = (1u << (exponentBits - 1)) - 1;
  uint32_t exponent = bias;
  // Within [1, 2), less the largest fraction's last step.
  auto top = static_cast<double>((1u << (mantissaBits + 1)) - 1) / (1u << mantissaBits);
  if (value < 1) {
    unsigned shifts = 0;
    while (value < 1) {
      value *= 2;
      ++shifts;
    }
    if (shifts >= bias) {
      return 0;
    }
    exponent = bias - shifts;
  } else if (value >= top) {
    unsigned shifts = 0;
    while (value > top) {
      value /= 2;
      ++shifts;
    }
    exponent = bias + shifts;
  }
  auto fraction = value - 1;
  auto mantissa = (fraction < 0) || (fraction > 1)
                      ? 0u
                      : static_cast<uint32_t>(fraction * (1u << mantissaBits));
  mantissa &= (1u << mantissaBits) - 1;
  exponent &= (1u << exponentBits) - 1;
  auto result = mantissa | (exponent << mantissaBits);
  if (negative && sign) {
    result |= 1u << (mantissaBits + exponentBits);
  }
  return result;
}

// A curve one of the stages' RAMs holds: points in powers of two, each its base and the step to the
// next, for red, green and blue, in the LUT data's 19-bit float (six exponent bits, twelve fraction
// bits, a sign); below the first a line from zero, and past the last its value.
struct CurveTable {
  // CM_DGAM_LUT_DATA's or CM_RGAM_LUT_DATA's words, in the order they are written: each point's
  // red, green and blue base, then their steps.
  std::vector<uint32_t> data;
  // The RAM's settings, consecutive registers from RAMA_START_CNTL_B (or RAMB's): START_CNTL_B, _G,
  // _R; SLOPE_CNTL_B, _G, _R; END_CNTL1_B, END_CNTL2_B, and G's and R's; then the regions, two to a
  // register, from REGION_0_1.
  std::vector<uint32_t> settings;

  bool operator==(const CurveTable &) const = default;
};

// Where a table's points are: each region is a power of two, from 2^`first` on, cut into two to the
// power of its entry in `segments` even steps, and a stage's RAM has settings for `registers` pairs
// of regions.
struct CurveLayout {
  int first = 0;
  std::vector<uint32_t> segments;
  size_t registers = 0;

  double start() const { return std::ldexp(1.0, first); }
  double end() const { return std::ldexp(1.0, first + static_cast<int>(segments.size())); }
};

// The regamma's REGION_0_1 to REGION_32_33, and the degamma's to REGION_14_15.
inline constexpr size_t kRegammaRegisters = 17;
inline constexpr size_t kDegammaRegisters = 8;

// The layout cm_helper_translate_curve_to_hw_format gives an SDR output's regamma: sixteen points
// in each power of two from 2^-12 to one, and two from 1 to 2.
inline CurveLayout regammaLayout() {
  CurveLayout layout{-12, std::vector<uint32_t>(12, 4), kRegammaRegisters};
  layout.segments.push_back(1);
  return layout;
}

// The one it gives PQ, eight points in each power of two from 2^-25, since PQ gives light far below
// one as many codes as light near it. Linux's goes on past one, which is 80 cd/m² there; here one
// is the brightest the display is sent, so it ends as the SDR one does.
inline CurveLayout pqLayout() {
  CurveLayout layout{-25, std::vector<uint32_t>(25, 3), kRegammaRegisters};
  layout.segments.push_back(1);
  return layout;
}

// The one cm_helper_translate_curve_to_degamma_hw_format gives a degamma: sixteen points in each
// power of two from 2^-12 to one.
inline CurveLayout degammaLayout() {
  return {-12, std::vector<uint32_t>(12, 4), kDegammaRegisters};
}

// The table with `layout`'s points for a curve, which gives what a channel, red, green or blue from
// zero, makes of a value from zero to one. Values past one are what one is.
inline CurveTable curveTable(const CurveLayout &layout,
                             const std::function<double(size_t channel, double value)> &curve) {
  std::vector<double> points;
  std::vector<uint32_t> offsets;
  for (size_t region = 0; region < layout.segments.size(); ++region) {
    offsets.push_back(static_cast<uint32_t>(points.size()));
    auto steps = 1u << layout.segments[region];
    for (uint32_t step = 0; step < steps; ++step) {
      points.push_back(std::ldexp(1.0 + static_cast<double>(step) / steps,
                                  layout.first + static_cast<int>(region)));
    }
  }
  offsets.push_back(static_cast<uint32_t>(points.size()));
  points.push_back(layout.end());

  std::array<std::vector<double>, 3> base;
  for (size_t channel = 0; channel < 3; ++channel) {
    for (auto point : points) {
      base[channel].push_back(curve(channel, point < 1 ? point : 1));
    }
  }

  CurveTable table;
  table.data.reserve((points.size() - 1) * 6);
  for (size_t point = 0; point + 1 < points.size(); ++point) {
    for (const auto &values : base) {
      table.data.push_back(customFloat(values[point], 6, 12, true));
    }
    for (const auto &values : base) {
      table.data.push_back(customFloat(values[point + 1] - values[point], 6, 12, true));
    }
  }

  // Blue, green and red, as the registers run.
  constexpr size_t kOrder[3] = {2, 1, 0};
  table.settings.resize(12 + layout.registers);
  for (size_t at = 0; at < 3; ++at) {
    const auto &values = base[kOrder[at]];
    table.settings[at] = customFloat(layout.start(), 6, 12, false);
    table.settings[3 + at] = customFloat(values.front() / layout.start(), 6, 12, false);
    table.settings[6 + 2 * at] = customFloat(layout.end(), 6, 10, false);
    table.settings[7 + 2 * at] = customFloat(values.back(), 6, 10, false) << 16;
  }
  // Each region's first point and its points as a power of two. The region after the last starts
  // where the points end, and has none.
  for (size_t region = 0; region < 2 * layout.registers; ++region) {
    auto offset = region < offsets.size() ? offsets[region] : 0;
    auto segments = region < layout.segments.size() ? layout.segments[region] : 0;
    table.settings[12 + region / 2] |= (offset | (segments << 12)) << (region % 2 ? 16 : 0);
  }
  return table;
}

// The regamma's table for a curve given as points: what each channel's linear value from 0 to 1 is
// encoded to, evenly spaced, red's, then green's, then blue's, each a 16-bit fraction of one.
// Nothing for fewer than two points a channel or a count that does not divide in three.
inline std::optional<CurveTable> regammaTable(std::span<const uint16_t> curve) {
  if ((curve.size() % 3) || (curve.size() < 6)) {
    return std::nullopt;
  }
  auto points = curve.size() / 3;
  return curveTable(regammaLayout(), [&](size_t channel, double value) {
    const auto *values = curve.data() + channel * points;
    auto at = value * (points - 1);
    auto below = static_cast<size_t>(at);
    auto above = below + 1 < points ? below + 1 : below;
    auto part = at - below;
    return (values[below] * (1 - part) + values[above] * part) / 65535.0;
  });
}

// The regamma's table for PQ, one being `peak` cd/m²; nothing for less than 1 or more than PQ's
// 10000.
inline std::optional<CurveTable> pqTable(double peak) {
  // Also refuses NaN.
  if (!((peak >= 1) && (peak <= 10000))) {
    return std::nullopt;
  }
  return curveTable(
      pqLayout(), [peak](size_t, double value) { return display::color::pqEncode(value * peak); });
}

// The degamma's table for sRGB's curve carried on to `headroom` times ordinary white, one decoding
// to one; nothing for a headroom outside 1 to 128.
inline std::optional<CurveTable> extendedSrgbTable(double headroom) {
  if (!((headroom >= 1) && (headroom <= 128))) {
    return std::nullopt;
  }
  return curveTable(degammaLayout(), [headroom](size_t, double value) {
    return display::color::headroomDecode(value, headroom);
  });
}

struct ColorBlocks {
  uint32_t degamma = kCmCurveBypass;
  uint32_t remap = kGamutRemapBypass;
  // CM_GAMUT_REMAP_C11_C12 to C33_C34: each row's three coefficients and offset, two to a register,
  // the first in the low half.
  std::array<uint32_t, 6> coefficients{};
  uint32_t regamma = kCmCurveBypass;
  // The tables of a degamma or a regamma of kCmCurveRamA (whichever RAM each is written to).
  std::shared_ptr<const CurveTable> degammaTable;
  std::shared_ptr<const CurveTable> regammaTable;

  void setDegamma(CurveTable table) {
    degamma = kCmCurveRamA;
    degammaTable = std::make_shared<const CurveTable>(std::move(table));
  }
  void setRegamma(CurveTable table) {
    regamma = kCmCurveRamA;
    regammaTable = std::make_shared<const CurveTable>(std::move(table));
  }

  bool bypassed() const {
    return (degamma == kCmCurveBypass) && (remap == kGamutRemapBypass) &&
           (regamma == kCmCurveBypass);
  }

  bool operator==(const ColorBlocks &other) const {
    auto same = [](const auto &one, const auto &two) {
      return (one == two) || (one && two && (*one == *two));
    };
    return (degamma == other.degamma) && (remap == other.remap) &&
           (coefficients == other.coefficients) && (regamma == other.regamma) &&
           same(degammaTable, other.degammaTable) && same(regammaTable, other.regammaTable);
  }
};

// The blocks for a transform: whether it decodes sRGB first and encodes sRGB last, and its matrix
// row by row, each row's three coefficients then its offset, or no numbers for none. Nothing for a
// matrix of another size, or with a number that is not finite or not within ±kCoefficientLimit.
inline std::optional<ColorBlocks> colorBlocks(bool degammaSrgb, std::span<const float> matrix,
                                              bool regammaSrgb) {
  if (!matrix.empty() && (matrix.size() != 12)) {
    return std::nullopt;
  }
  ColorBlocks blocks;
  blocks.degamma = degammaSrgb ? kCmCurveSrgb : kCmCurveBypass;
  blocks.regamma = regammaSrgb ? kCmCurveSrgb : kCmCurveBypass;
  if (matrix.empty()) {
    return blocks;
  }
  for (auto value : matrix) {
    // Also false for NaN.
    if (!((value > -kCoefficientLimit) && (value < kCoefficientLimit))) {
      return std::nullopt;
    }
  }
  blocks.remap = kGamutRemapCoefficients;
  for (size_t index = 0; index < 6; ++index) {
    blocks.coefficients[index] =
        s2d13(matrix[2 * index]) | (uint32_t{s2d13(matrix[2 * index + 1])} << 16);
  }
  return blocks;
}
} // namespace desktop::amdgpu
