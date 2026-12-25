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
#include <utility>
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

double decodeFloat(uint32_t word, unsigned mantissaBits) {
  auto mantissa = word & ((1u << mantissaBits) - 1);
  auto exponent = (word >> mantissaBits) & 0x3f;
  auto negative = (word >> (mantissaBits + 6)) & 1;
  if (!exponent && !mantissa) {
    return 0.0;
  }
  auto value = std::ldexp(1.0 + static_cast<double>(mantissa) / (1u << mantissaBits),
                          static_cast<int>(exponent) - 31);
  return negative ? -value : value;
}

// A region's first point and segments, from REGION_0_1 on.
std::pair<uint32_t, uint32_t> regionOf(const CurveTable &table, size_t index) {
  auto word = table.settings[12 + index / 2] >> ((index % 2) * 16);
  return {word & 0x1ff, (word >> 12) & 0x7};
}

// What a stage makes of a value: a line below the first region, the last value from the end on, and
// between them the point it falls after plus its share of the step to the next. A value below zero,
// as a color outside the space converted to has, ends as zero.
double evaluate(const CurveTable &table, size_t channel, double x) {
  if (x < 0) {
    return 0;
  }
  auto blueFirst = 2 - channel;
  auto start = decodeFloat(table.settings[blueFirst], 12);
  if (x < start) {
    return decodeFloat(table.settings[3 + blueFirst], 12) * x;
  }
  if (x >= decodeFloat(table.settings[6 + 2 * blueFirst], 10)) {
    return decodeFloat(table.settings[7 + 2 * blueFirst] >> 16, 10);
  }
  auto power = static_cast<int>(std::floor(std::log2(x)));
  auto index = static_cast<size_t>(power - static_cast<int>(std::lround(std::log2(start))));
  auto [first, segments] = regionOf(table, index);
  auto position = (x / std::ldexp(1.0, power) - 1) * (1u << segments);
  auto point = first + static_cast<size_t>(position);
  auto part = position - std::floor(position);
  return decodeFloat(table.data[point * 6 + channel], 12) +
         part * decodeFloat(table.data[point * 6 + 3 + channel], 12);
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
  // then evaluated the way the regamma does.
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
    check("region 0 starts at point 0 with 16 points",
          regionOf(*table, 0) == std::pair<uint32_t, uint32_t>{0, 4});
    check("region 12 starts at point 192 with 2",
          regionOf(*table, 12) == std::pair<uint32_t, uint32_t>{192, 1});
    check("the region after the last starts past the points",
          regionOf(*table, 13) == std::pair<uint32_t, uint32_t>{194, 0});
    check("it has settings for 34 regions", table->settings.size() == 29);
    double worst = 0;
    for (int step = 0; step <= 4096; ++step) {
      auto x = step / 4096.0;
      for (size_t channel = 0; channel < 3; ++channel) {
        auto error = std::abs(evaluate(*table, channel, x) - encode(x));
        worst = error > worst ? error : worst;
      }
    }
    // The table's own steps and the 12-bit fractions: well within an 8-bit step.
    check("the regamma follows sRGB's curve to within 1/1000", worst < 0.001);
    if (worst >= 0.001) {
      printf("  worst error %.6f\n", worst);
    }
    check("its end is one", decodeFloat(table->settings[7] >> 16, 10) == 1.0);
  }
  check("a curve that does not divide in three is refused",
        !regammaTable(std::vector<uint16_t>(1000, 0)));

  // An output in HDR: what the compositor composes, sRGB's curve carried on past ordinary white,
  // through the degamma, a conversion to BT.2020 and PQ's encoding, against the arithmetic itself,
  // for displays from dim to bright. Within half of one of the ten-bit steps the link carries,
  // which is what rounding to one costs, over every value the composition holds.
  namespace color = desktop::display::color;
  auto conversion = color::conversion(color::kDisplayP3, color::kBt2020)->rows;
  std::vector<float> rows;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      rows.push_back(static_cast<float>(conversion[row][column]));
    }
    rows.push_back(0);
  }
  for (auto range : {color::HdrRange{203, 400}, color::HdrRange{203, 1000},
                     color::HdrRange{100, 4000}, color::HdrRange{250, 250}}) {
    auto degamma = extendedSrgbTable(range.headroom());
    auto regamma = pqTable(range.peak);
    auto hdr = colorBlocks(false, rows, false);
    check("an HDR output's tables are made", degamma && regamma && hdr);
    if (!degamma || !regamma || !hdr) {
      continue;
    }
    check("the degamma has 192 points and settings for 16 regions",
          (degamma->data.size() == 192 * 6) && (degamma->settings.size() == 20));
    check("PQ's regamma has 202 points",
          (regamma->data.size() == 202 * 6) && (regamma->settings.size() == 29));
    auto coefficient = [&](size_t row, size_t column) {
      auto at = 4 * row + column;
      return static_cast<int16_t>(hdr->coefficients[at / 2] >> (16 * (at % 2))) / 8192.0;
    };
    double worst = 0;
    for (int step = 0; step <= 1023; ++step) {
      auto value = step / 1023.0;
      // Gray, and the first channel alone, whose conversion mixes all three.
      for (auto others : {1.0, 0.0}) {
        std::array<double, 3> given = {value, value * others, value * others};
        for (size_t row = 0; row < 3; ++row) {
          double shown = 0, meant = 0;
          for (size_t column = 0; column < 3; ++column) {
            shown += coefficient(row, column) * evaluate(*degamma, column, given[column]);
            meant +=
                conversion[row][column] * color::headroomDecode(given[column], range.headroom());
          }
          auto error =
              std::abs(evaluate(*regamma, row, shown) - color::pqEncode(meant * range.peak));
          worst = error > worst ? error : worst;
        }
      }
    }
    check("the pipe encodes what is composed to within half a ten-bit step", worst < 0.5 / 1023);
    if (worst >= 0.5 / 1023) {
      printf("  worst error %.6f at a white of %.0f and a peak of %.0f\n", worst, range.white,
             range.peak);
    }
    auto white =
        evaluate(*regamma, 1, evaluate(*degamma, 1, 1 / color::headroomScale(range.headroom())));
    check("ordinary white is shown as bright as asked",
          std::abs(color::pqDecode(white) / range.white - 1) < 0.01);
  }
  check("a headroom below one is refused", !extendedSrgbTable(0.5));
  check("a peak past PQ's is refused", !pqTable(20000));
  check("a peak that is not a number is refused",
        !pqTable(std::numeric_limits<double>::quiet_NaN()));

  if (failures) {
    printf("%d color block check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
