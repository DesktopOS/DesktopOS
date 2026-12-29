/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display pipe color
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <display/color.h>
#include <optional>
#include <span>
#include <vector>

// What a pipe's color blocks hold for Output.setColor: the pre-CSC gamma LUT (the degamma), the
// pipe CSC and the post-CSC gamma LUT, as Linux's intel_color.c programs them for display 14 and
// later, but for the LUT's logarithmic mode, which Linux does not use. Arithmetic only, so it is
// tested on the build machine. See The pipe's color in the README and services/color.md, The
// display engine.
namespace desktop::intel_gpu::color {

// GAMMA_MODE: each LUT on or bypassed, and the post-CSC LUT's mode (icl_gamma_mode).
inline constexpr uint32_t kPreCscGamma = 1u << 31;  // PRE_CSC_GAMMA_ENABLE
inline constexpr uint32_t kPostCscGamma = 1u << 30; // POST_CSC_GAMMA_ENABLE
inline constexpr uint32_t kGamma10Bit = 1;          // GAMMA_MODE_MODE_10BIT
inline constexpr uint32_t kGammaLogarithmic = 3;    // the 12-bit logarithmic mode, from display 13
// PIPE_CSC_MODE: the CSC on (icl_csc_mode).
inline constexpr uint32_t kCscEnable = 1u << 31; // ICL_CSC_ENABLE

// The pre-CSC LUT: 129 points evenly spaced from 0 to 1, which the pipe interpolates between, then
// two for inputs of 3 and 7, held at 1 as Linux holds them (glk_load_degamma_lut). Each is 3.24
// from display 14 (mtl_degamma_lut), and the one LUT serves all three channels.
inline constexpr size_t kDegammaPoints = 129;
inline constexpr size_t kDegammaEntries = 131;
inline constexpr uint32_t kDegammaOne = 1u << 24;

// The post-CSC LUT in 10-bit mode: 1024 points evenly spaced from 0 to 1, each channel's value in
// ten bits, red in bits 29:20, green in 19:10 and blue in 9:0 (ilk_lut_10), the nearest below an
// input taken as it is; and what inputs past 1 become, in each channel's PREC_PAL_EXT_GC_MAX and
// PREC_PAL_EXT2_GC_MAX in u3.16 (ivb_load_lut_ext_max, glk_load_lut_ext2_max).
inline constexpr size_t kGammaPoints = 1024;
inline constexpr uint32_t kGammaOne = 1u << 16;

// And in its logarithmic mode, which the pipe interpolates in, as Intel's display programmer's
// reference lays it out ("12 bit Logarithmic Gamma Mode"): a point at 0, then each power of two
// from 2^-24 to 2^-1 cut into even steps, as many as kLogarithmicSteps says. A point is two words,
// each channel's value in sixteen bits: the low six of each in the first, at the top of the ten
// bits it has in 10-bit mode, and the high ten in the second. What an input of 1 becomes is in each
// channel's PREC_PAL_GC_MAX, in u1.16.
inline constexpr std::array<uint8_t, 24> kLogarithmicSteps = {
    1, 2, 2, 2, 2, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 64, 64, 64, 32, 32, 32, 32, 32};
inline constexpr size_t kLogarithmicPoints = 510;

// Where those points are, from 0 to 1.
inline std::vector<double> logarithmicPoints() {
  std::vector<double> points{0};
  for (int power = 0; power < 24; ++power) {
    auto steps = kLogarithmicSteps[static_cast<size_t>(power)];
    for (int step = 0; step < steps; ++step) {
      points.push_back(std::ldexp(1 + double(step) / steps, power - 24));
    }
  }
  return points;
}

// The largest a coefficient's magnitude may be, short of 4: the CSC's coefficients have exponents
// up to 2 (CTM_COEFF_4_0 in ilk_csc_convert_ctm).
inline constexpr double kCoefficientLimit = 4.0;

// A CSC coefficient as ilk_csc_convert_ctm converts a U32.32 magnitude and its sign: the sign in
// bit 15, an exponent code in bits 14:12 that picks where a nine-bit mantissa's window sits, and
// the mantissa, rounded, in bits 11:3. Zero is 0x3000 and one 0x7800, as xe wrote them on the
// XPS 13. Magnitudes at or past 4 are held just below it.
inline uint16_t coefficient(double value) {
  constexpr uint64_t kOne = uint64_t{1} << 32;
  auto magnitude = std::fabs(value);
  uint64_t fixed = magnitude >= kCoefficientLimit
                       ? 4 * kOne - 1
                       : static_cast<uint64_t>(std::ldexp(magnitude, 32));
  // ILK_CSC_COEFF_FP: the mantissa's nine bits and three below them, rounded at the third.
  auto mantissa = [fixed](unsigned fractionBits) {
    auto shifted = (fixed >> (32 - fractionBits - 3)) + 4;
    return static_cast<uint16_t>((shifted > 0xfff ? 0xfff : shifted) & 0xff8);
  };
  uint16_t coded = value < 0 ? 0x8000 : 0;
  if (fixed < kOne / 8) {
    coded |= (3u << 12) | mantissa(12);
  } else if (fixed < kOne / 4) {
    coded |= (2u << 12) | mantissa(11);
  } else if (fixed < kOne / 2) {
    coded |= (1u << 12) | mantissa(10);
  } else if (fixed < kOne) {
    coded |= mantissa(9);
  } else if (fixed < 2 * kOne) {
    coded |= (7u << 12) | mantissa(8);
  } else {
    coded |= (6u << 12) | mantissa(7);
  }
  return coded;
}

// A CSC post-offset: thirteen bits of two's complement with twelve of fraction, as
// ILK_CSC_POSTOFF_LIMITED_RANGE has 16/255, so from -1 to just below 1, where it is held.
inline uint16_t offset(double value) {
  auto steps = std::lround(value * 4096.0);
  steps = steps < -4096 ? -4096 : (steps > 4095 ? 4095 : steps);
  return static_cast<uint16_t>(steps & 0x1fff);
}

// A stage's curve as Output.setColor gives it: none, sRGB's, a table of red's, green's and blue's
// points, each evenly spaced from 0 to 1 and a fraction of one in sixteen bits, or HDR's two: as a
// degamma, sRGB's carried on to `extent` times ordinary white, and as a regamma, PQ with one at
// `extent` cd/m².
struct Curve {
  enum class Kind { kIdentity, kSrgb, kTable, kExtendedSrgb, kPq };
  Kind kind = Kind::kIdentity;
  std::vector<uint16_t> table;
  double extent = 0;
};

// What the pipe's color registers hold: each LUT's words, empty where it is bypassed, the CSC's
// coefficients and post-offsets, row by row, where it is on, and whether the post-CSC LUT is in its
// logarithmic mode, with what it makes of each channel's 1 and past it in sixteen bits of fraction.
struct PipeColor {
  std::vector<uint32_t> degamma;
  bool csc = false;
  std::array<uint16_t, 9> coefficients{};
  std::array<uint16_t, 3> offsets{};
  std::vector<uint32_t> gamma;
  bool logarithmic = false;
  std::array<uint32_t, 3> gammaMaximum{};

  uint32_t gammaMode() const {
    return (degamma.empty() ? 0 : kPreCscGamma) |
           (gamma.empty() ? 0 : (kPostCscGamma | (logarithmic ? kGammaLogarithmic : kGamma10Bit)));
  }
  uint32_t cscMode() const { return csc ? kCscEnable : 0; }
  bool converts() const { return !degamma.empty() || csc || !gamma.empty(); }

  bool operator==(const PipeColor &) const = default;
};

// A table's value for channel `channel` at x from 0 to 1, between its two nearest points.
inline double sample(const Curve &curve, size_t channel, double x) {
  auto points = curve.table.size() / 3;
  const auto *values = curve.table.data() + channel * points;
  auto at = x <= 0 ? 0.0 : (x >= 1 ? static_cast<double>(points - 1) : x * (points - 1));
  auto below = static_cast<size_t>(at);
  auto above = below + 1 < points ? below + 1 : below;
  auto part = at - below;
  return (values[below] * (1 - part) + values[above] * part) / 65535.0;
}

// Whether a table has from 2 to 4096 points for each of three channels.
inline bool tabled(const Curve &curve) {
  auto points = curve.table.size() / 3;
  return !(curve.table.size() % 3) && (points >= 2) && (points <= 4096);
}

// The post-CSC LUT in its logarithmic mode, for a curve that encodes light: `encoded` gives what a
// channel's light from 0 to 1 becomes, from 0 to 1. The mode takes no curve that falls, as a
// calibration's may in places, so there the channel is held at the most it has reached.
template <typename Encoded> void setLogarithmic(PipeColor &color, const Encoded &encoded) {
  std::array<uint32_t, 3> reached{};
  auto next = [&](size_t channel, double light) {
    auto value = std::clamp(encoded(channel, light), 0.0, 1.0) * kGammaOne;
    reached[channel] = std::max(reached[channel], static_cast<uint32_t>(std::lround(value)));
    return reached[channel];
  };
  color.logarithmic = true;
  color.gamma.reserve(2 * kLogarithmicPoints);
  for (auto point : logarithmicPoints()) {
    uint32_t low = 0, high = 0;
    for (size_t channel = 0; channel < 3; ++channel) {
      auto value = std::min(next(channel, point), kGammaOne - 1);
      low |= (value & 0x3f) << (24 - 10 * channel);
      high |= (value >> 6) << (20 - 10 * channel);
    }
    color.gamma.push_back(low);
    color.gamma.push_back(high);
  }
  for (size_t channel = 0; channel < 3; ++channel) {
    color.gammaMaximum[channel] = next(channel, 1);
  }
}

// And in its 10-bit mode, for a curve whose inputs are a picture's own values of ten bits.
template <typename Encoded> void setDirect(PipeColor &color, const Encoded &encoded) {
  auto value = [&](size_t channel, double x, uint32_t one) {
    return static_cast<uint32_t>(std::lround(std::clamp(encoded(channel, x), 0.0, 1.0) * one));
  };
  color.gamma.reserve(kGammaPoints);
  for (size_t point = 0; point < kGammaPoints; ++point) {
    auto x = static_cast<double>(point) / (kGammaPoints - 1);
    uint32_t word = 0;
    for (size_t channel = 0; channel < 3; ++channel) {
      word |= value(channel, x, 1023) << (20 - 10 * channel);
    }
    color.gamma.push_back(word);
  }
  for (size_t channel = 0; channel < 3; ++channel) {
    color.gammaMaximum[channel] = value(channel, 1, kGammaOne);
  }
}

// What the pipe's color registers hold for a transform: the degamma, a matrix of twelve numbers
// (each row's three coefficients then its offset) or none, and the regamma. Nothing for a transform
// the pipe cannot hold: a table of too few or too many points, a degamma table whose channels
// differ, since the one LUT serves them all, a matrix of another size or with a number not within
// ±kCoefficientLimit, or one of HDR's curves in the other's stage or of an extent
// Output.setColor does not take. An offset past what the CSC holds, ±1, is held at its end.
inline std::optional<PipeColor> pipeColor(const Curve &degamma, std::span<const float> matrix,
                                          const Curve &regamma) {
  using Kind = Curve::Kind;
  // Also false for NaN.
  auto within = [](const Curve &curve, double most) {
    return (curve.extent >= 1) && (curve.extent <= most);
  };
  if ((degamma.kind == Kind::kPq) || (regamma.kind == Kind::kExtendedSrgb) ||
      ((degamma.kind == Kind::kExtendedSrgb) && !within(degamma, 128)) ||
      ((regamma.kind == Kind::kPq) && !within(regamma, 10000))) {
    return std::nullopt;
  }
  PipeColor color;
  if (!matrix.empty()) {
    if (matrix.size() != 12) {
      return std::nullopt;
    }
    for (auto value : matrix) {
      // Also false for NaN.
      if (!((value > -kCoefficientLimit) && (value < kCoefficientLimit))) {
        return std::nullopt;
      }
    }
    color.csc = true;
    for (size_t row = 0; row < 3; ++row) {
      for (size_t column = 0; column < 3; ++column) {
        color.coefficients[row * 3 + column] = coefficient(matrix[row * 4 + column]);
      }
      color.offsets[row] = offset(matrix[row * 4 + 3]);
    }
  }

  if (degamma.kind == Kind::kTable) {
    if (!tabled(degamma)) {
      return std::nullopt;
    }
    auto points = degamma.table.size() / 3;
    for (size_t index = 0; index < points; ++index) {
      if ((degamma.table[index] != degamma.table[points + index]) ||
          (degamma.table[index] != degamma.table[2 * points + index])) {
        return std::nullopt;
      }
    }
  }
  if (degamma.kind != Kind::kIdentity) {
    color.degamma.reserve(kDegammaEntries);
    for (size_t point = 0; point < kDegammaPoints; ++point) {
      auto x = static_cast<double>(point) / (kDegammaPoints - 1);
      auto light = degamma.kind == Kind::kSrgb ? display::color::srgbDecode(x)
                   : degamma.kind == Kind::kExtendedSrgb
                       ? display::color::headroomDecode(x, degamma.extent)
                       : sample(degamma, 0, x);
      color.degamma.push_back(static_cast<uint32_t>(std::lround(light * kDegammaOne)));
    }
    color.degamma.resize(kDegammaEntries, kDegammaOne);
  }

  if (regamma.kind == Kind::kTable && !tabled(regamma)) {
    return std::nullopt;
  }
  if (regamma.kind == Kind::kIdentity) {
    return color;
  }
  auto encoded = [&regamma](size_t channel, double x) {
    return regamma.kind == Kind::kSrgb ? display::color::srgbEncode(x)
           : regamma.kind == Kind::kPq ? display::color::pqEncode(x * regamma.extent)
                                       : sample(regamma, channel, x);
  };
  // A table with no degamma before it is of the picture's own values, one of its points for each.
  if ((regamma.kind == Kind::kTable) && (degamma.kind == Kind::kIdentity)) {
    setDirect(color, encoded);
  } else {
    setLogarithmic(color, encoded);
  }
  return color;
}
} // namespace desktop::intel_gpu::color
