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
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

// What a pipe's DPP color blocks hold for Output.setColor: its degamma, gamut remap and regamma,
// as Linux's dcn10_dpp_cm.c programs them. Arithmetic only, so it is tested on the build machine.
// See Color in the README and services/color-proposal.md, The display engine.
namespace desktop::amdgpu {

// CM_DGAM_CONTROL's and CM_RGAM_CONTROL's LUT_MODE: the stage bypassed, or sRGB's curve from the
// block's ROM, decoding in the degamma and encoding in the regamma (dpp1_set_degamma's
// IPP_DEGAMMA_MODE_HW_sRGB, dpp1_cm_set_regamma_pwl's OPP_REGAMMA_SRGB).
inline constexpr uint32_t kCmCurveMask = 0x00000007;
inline constexpr uint32_t kCmCurveBypass = 0;
inline constexpr uint32_t kCmCurveSrgb = 1;
// CM_RGAM_CONTROL's LUT_MODE for its two RAMs, A and B (dpp1_cm_set_regamma_pwl's
// OPP_REGAMMA_USER): a new table is written into the one not in use and then switched to.
inline constexpr uint32_t kRgamRamA = 3;
inline constexpr uint32_t kRgamRamB = 4;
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

// A curve the regamma's RAM holds, as cm_helper_translate_curve_to_hw_format lays out one for an
// SDR output: 194 points, sixteen in each power of two from 2^-12 to 2^0 and two from 1 to 2, the
// last one's value at 2; below 2^-12 a line from zero. Each point is its base and the step to the
// next, for red, green and blue, in the LUT data's 19-bit float (six exponent bits, twelve fraction
// bits, a sign).
struct RegammaTable {
  static constexpr size_t kPoints = 194;
  static constexpr int kFirstRegion = -12;
  static constexpr size_t kRegions = 34;

  // CM_RGAM_LUT_DATA's words, in the order they are written: each point's red, green and blue base,
  // then their steps.
  std::vector<uint32_t> data;
  // The RAM's settings, consecutive registers from CM_RGAM_RAMA_START_CNTL_B (or RAMB's):
  // START_CNTL_B, _G, _R; SLOPE_CNTL_B, _G, _R; END_CNTL1_B, END_CNTL2_B, and G's and R's; then
  // REGION_0_1 to REGION_32_33.
  std::array<uint32_t, 29> settings{};

  bool operator==(const RegammaTable &) const = default;
};

// Where each of the regamma's points is: sixteen even steps across [2^k, 2^(k+1)) for k from -12 to
// -1, then 1 and, for the last point, 2.
inline double regammaPoint(size_t point) {
  if (point >= RegammaTable::kPoints - 1) {
    return 2;
  }
  if (point >= 192) {
    return 1;
  }
  auto region = static_cast<int>(point / 16) + RegammaTable::kFirstRegion;
  return std::ldexp(1.0 + static_cast<double>(point % 16) / 16, region);
}

// The table for `curve`: what each channel's linear value from 0 to 1 is encoded to, `points` of
// them evenly spaced, red's, then green's, then blue's, each a 16-bit fraction of one. Values past
// one are the last point's. Nothing for fewer than two points a channel or a count that does not
// divide in three.
inline std::optional<RegammaTable> regammaTable(std::span<const uint16_t> curve) {
  if ((curve.size() % 3) || (curve.size() < 6)) {
    return std::nullopt;
  }
  auto points = curve.size() / 3;
  auto sample = [&](size_t channel, double x) {
    const auto *values = curve.data() + channel * points;
    auto at = x <= 0 ? 0.0 : (x >= 1 ? static_cast<double>(points - 1) : x * (points - 1));
    auto below = static_cast<size_t>(at);
    auto above = below + 1 < points ? below + 1 : below;
    auto part = at - below;
    return (values[below] * (1 - part) + values[above] * part) / 65535.0;
  };

  std::array<std::array<double, RegammaTable::kPoints + 1>, 3> base{};
  for (size_t channel = 0; channel < 3; ++channel) {
    for (size_t point = 0; point < RegammaTable::kPoints; ++point) {
      base[channel][point] = sample(channel, regammaPoint(point));
    }
    base[channel][RegammaTable::kPoints] = base[channel][RegammaTable::kPoints - 1];
  }

  RegammaTable table;
  table.data.reserve(RegammaTable::kPoints * 6);
  for (size_t point = 0; point < RegammaTable::kPoints; ++point) {
    for (size_t channel = 0; channel < 3; ++channel) {
      table.data.push_back(customFloat(base[channel][point], 6, 12, true));
    }
    for (size_t channel = 0; channel < 3; ++channel) {
      table.data.push_back(
          customFloat(base[channel][point + 1] - base[channel][point], 6, 12, true));
    }
  }

  // Blue, green and red, as the registers run.
  constexpr size_t kOrder[3] = {2, 1, 0};
  auto start = std::ldexp(1.0, RegammaTable::kFirstRegion);
  for (size_t at = 0; at < 3; ++at) {
    auto channel = kOrder[at];
    table.settings[at] = customFloat(start, 6, 12, false);
    table.settings[3 + at] = customFloat(base[channel][0] / start, 6, 12, false);
    table.settings[6 + 2 * at] = customFloat(2.0, 6, 10, false);
    table.settings[7 + 2 * at] = customFloat(base[channel][RegammaTable::kPoints - 1], 6, 10, false)
                                 << 16;
  }

  // Each region's first point and its points as a power of two: four for the twelve from 2^-12,
  // one for [1, 2), and none after.
  std::array<uint32_t, RegammaTable::kRegions> offsets{}, segments{};
  for (size_t region = 0; region < 12; ++region) {
    offsets[region] = static_cast<uint32_t>(region * 16);
    segments[region] = 4;
  }
  offsets[12] = 192;
  segments[12] = 1;
  offsets[13] = 194;
  for (size_t pair = 0; pair < RegammaTable::kRegions / 2; ++pair) {
    table.settings[12 + pair] = offsets[2 * pair] | (segments[2 * pair] << 12) |
                                (offsets[2 * pair + 1] << 16) | (segments[2 * pair + 1] << 28);
  }
  return table;
}

struct ColorBlocks {
  uint32_t degamma = kCmCurveBypass;
  uint32_t remap = kGamutRemapBypass;
  // CM_GAMUT_REMAP_C11_C12 to C33_C34: each row's three coefficients and offset, two to a register,
  // the first in the low half.
  std::array<uint32_t, 6> coefficients{};
  uint32_t regamma = kCmCurveBypass;
  // The regamma's table, for a regamma of kRgamRamA (whichever RAM it is written to).
  std::shared_ptr<const RegammaTable> table;

  bool bypassed() const {
    return (degamma == kCmCurveBypass) && (remap == kGamutRemapBypass) &&
           (regamma == kCmCurveBypass);
  }

  bool operator==(const ColorBlocks &other) const {
    return (degamma == other.degamma) && (remap == other.remap) &&
           (coefficients == other.coefficients) && (regamma == other.regamma) &&
           ((table == other.table) || (table && other.table && (*table == *other.table)));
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
