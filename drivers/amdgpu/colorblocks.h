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
#include <cstdint>
#include <optional>
#include <span>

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

struct ColorBlocks {
  uint32_t degamma = kCmCurveBypass;
  uint32_t remap = kGamutRemapBypass;
  // CM_GAMUT_REMAP_C11_C12 to C33_C34: each row's three coefficients and offset, two to a register,
  // the first in the low half.
  std::array<uint32_t, 6> coefficients{};
  uint32_t regamma = kCmCurveBypass;

  bool bypassed() const {
    return (degamma == kCmCurveBypass) && (remap == kGamutRemapBypass) &&
           (regamma == kCmCurveBypass);
  }

  bool operator==(const ColorBlocks &) const = default;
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
