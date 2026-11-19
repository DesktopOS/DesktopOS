/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display color block tests
 *   Desktop Drivers
 **********************************************************/
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include "colorblocks.h"

using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  // S2.13: one is 0x2000, as the output matrix's identity (kOcscIdentity) has it, and negative
  // values are two's complement.
  check("one is 0x2000", s2d13(1.0) == 0x2000);
  check("zero is zero", s2d13(0.0) == 0);
  check("minus one is 0xe000", s2d13(-1.0) == 0xe000);
  check("a half is 0x1000", s2d13(0.5) == 0x1000);
  check("the smallest step rounds to the nearest",
        (s2d13(1.4 / 8192) == 1) && (s2d13(1.6 / 8192) == 2));
  check("negative steps round to the nearest", s2d13(-1.6 / 8192) == 0xfffe);
  check("four is held at the largest", s2d13(4.0) == 0x7fff);
  check("minus four is the least", s2d13(-4.0) == 0x8000);

  // The identity matrix lays out as the output matrix's identity does.
  const std::vector<float> identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  auto blocks = colorBlocks(true, identity, true);
  check("an identity matrix is coefficients", blocks && (blocks->remap == kGamutRemapCoefficients));
  if (blocks) {
    const std::array<uint32_t, 6> expected = {0x00002000, 0, 0x20000000, 0, 0, 0x00002000};
    check("its coefficients are the output matrix identity's", blocks->coefficients == expected);
    check("both curves are sRGB's",
          (blocks->degamma == kCmCurveSrgb) && (blocks->regamma == kCmCurveSrgb));
    check("it is not bypassed", !blocks->bypassed());
  }

  // sRGB to Display P3, rounded: each row's first coefficient in the low half.
  const std::vector<float> toP3 = {0.8225f, 0.1774f, 0,       0,       0.0332f, 0.9669f,
                                   0,       0,       0.0171f, 0.0724f, 0.9108f, 0};
  auto p3 = colorBlocks(true, toP3, true);
  check("a conversion's coefficients are laid out row by row",
        p3 && (p3->coefficients[0] == ((uint32_t{s2d13(0.1774)} << 16) | s2d13(0.8225))) &&
            (p3->coefficients[2] == ((uint32_t{s2d13(0.9669)} << 16) | s2d13(0.0332))) &&
            (p3->coefficients[5] == s2d13(0.9108)));

  auto none = colorBlocks(false, {}, false);
  check("no curves and no matrix bypass every block", none && none->bypassed());
  check("a matrix of another size is refused",
        !colorBlocks(true, std::vector<float>(9, 0.0f), true));
  auto huge = identity;
  huge[0] = 4.5f;
  check("a coefficient past four is refused", !colorBlocks(true, huge, true));
  auto undefined = identity;
  undefined[4] = std::numeric_limits<float>::quiet_NaN();
  check("a coefficient that is not a number is refused", !colorBlocks(true, undefined, true));

  // The 19-bit float: 1 is exponent 31 and no fraction, a half one exponent lower, 1.5 half the
  // fraction, and the sign above them.
  check("1.0 is 0x1f000", customFloat(1.0, 6, 12, true) == 0x1f000);
  check("0.5 is 0x1e000", customFloat(0.5, 6, 12, true) == 0x1e000);
  check("1.5 is 0x1f800", customFloat(1.5, 6, 12, true) == 0x1f800);
  check("-0.5 has the sign", customFloat(-0.5, 6, 12, true) == 0x5e000);
  check("2^-12 is exponent 19", customFloat(1.0 / 4096, 6, 12, false) == 0x13000);
  check("2 in ten fraction bits is 0x8000", customFloat(2.0, 6, 10, false) == 0x8000);
  check("too small a value is zero", customFloat(std::ldexp(1.0, -40), 6, 12, true) == 0);

  // sRGB's encoding as a table of 1024 points a channel, as the compositor gives a profile's curve,
  // then evaluated the way the regamma does: a line below 2^-12, and above it the point a value
  // falls after plus its share of the step to the next.
  auto encode = [](double linear) {
    return linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1 / 2.4) - 0.055;
  };
  std::vector<uint16_t> curve(3 * 1024);
  for (size_t channel = 0; channel < 3; ++channel) {
    for (size_t point = 0; point < 1024; ++point) {
      curve[channel * 1024 + point] =
          static_cast<uint16_t>(std::lround(encode(point / 1023.0) * 65535));
    }
  }
  auto table = regammaTable(curve);
  check("a table of 1024 points a channel is taken", table.has_value());
  if (table) {
    check("it has 194 points of six words", table->data.size() == 194 * 6);
    auto decode = [](uint32_t word, unsigned mantissaBits) {
      auto mantissa = word & ((1u << mantissaBits) - 1);
      auto exponent = (word >> mantissaBits) & 0x3f;
      auto negative = (word >> (mantissaBits + 6)) & 1;
      if (!exponent && !mantissa) {
        return 0.0;
      }
      auto value = std::ldexp(1.0 + static_cast<double>(mantissa) / (1u << mantissaBits),
                              static_cast<int>(exponent) - 31);
      return negative ? -value : value;
    };
    // Regions: the first point and segments of each, from REGION_0_1 on.
    auto region = [&](size_t index) {
      auto word = table->settings[12 + index / 2] >> ((index % 2) * 16);
      return std::pair<uint32_t, uint32_t>{word & 0x1ff, (word >> 12) & 0x7};
    };
    check("region 0 starts at point 0 with 16 points",
          region(0) == std::pair<uint32_t, uint32_t>{0, 4});
    check("region 12 starts at point 192 with 2",
          region(12) == std::pair<uint32_t, uint32_t>{192, 1});
    auto evaluate = [&](size_t channel, double x) {
      auto start = std::ldexp(1.0, -12);
      if (x < start) {
        return decode(table->settings[3 + (2 - channel)], 12) * x;
      }
      auto power = static_cast<int>(std::floor(std::log2(x)));
      auto index = static_cast<size_t>(power + 12);
      auto [first, segments] = region(index);
      auto position = (x / std::ldexp(1.0, power) - 1) * (1u << segments);
      auto point = first + static_cast<size_t>(position);
      auto part = position - std::floor(position);
      return decode(table->data[point * 6 + channel], 12) +
             part * decode(table->data[point * 6 + 3 + channel], 12);
    };
    double worst = 0;
    for (int step = 0; step <= 4096; ++step) {
      auto x = step / 4096.0;
      for (size_t channel = 0; channel < 3; ++channel) {
        auto error = std::abs(evaluate(channel, x) - encode(x));
        worst = error > worst ? error : worst;
      }
    }
    // The table's own steps and the 12-bit fractions: well within an 8-bit step.
    check("the regamma follows sRGB's curve to within 1/1000", worst < 0.001);
    if (worst >= 0.001) {
      printf("  worst error %.6f\n", worst);
    }
    check("its end is one", decode(table->settings[7] >> 16, 10) == 1.0);
  }
  check("a curve that does not divide in three is refused",
        !regammaTable(std::vector<uint16_t>(1000, 0)));

  if (failures) {
    printf("%d color block check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
