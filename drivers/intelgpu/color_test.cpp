/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display pipe color tests
 *   Desktop Drivers
 **********************************************************/
#include "color.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace desktop::intel_gpu::color;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void checkValue(const char *what, uint32_t got, uint32_t wanted) {
  if (got != wanted) {
    printf("%s: %08x, wanted %08x\n", what, got, wanted);
    ++failures;
  }
}

// What a coefficient's code stands for, as the pipe reads it back (ilk_csc_convert_ctm in reverse).
double decoded(uint16_t code) {
  static const int kFractionBits[8] = {9, 10, 11, 12, 0, 0, 7, 8};
  auto value = std::ldexp((code >> 3) & 0x1ff, -kFractionBits[(code >> 12) & 7]);
  return (code & 0x8000) ? -value : value;
}

Curve srgb() { return {Curve::Kind::kSrgb, {}, 0}; }
Curve identity() { return {}; }

// What the pipe's logarithmic LUT makes of a light from 0 to 1, in ten-bit codes: its two nearest
// points, as they were coded, interpolated between.
double interpolated(const PipeColor &color, const std::vector<double> &points, double light) {
  auto valueAt = [&](size_t index) -> double {
    if (index == points.size()) {
      return color.gammaMaximum;
    }
    auto low = color.gamma[2 * index], high = color.gamma[2 * index + 1];
    return ((high & 0x3ff) << 6) | ((low >> 4) & 0x3f);
  };
  auto above =
      static_cast<size_t>(std::upper_bound(points.begin(), points.end(), light) - points.begin());
  auto from = points[above - 1];
  auto to = above == points.size() ? 1.0 : points[above];
  auto part = (light - from) / (to - from);
  return (valueAt(above - 1) * (1 - part) + valueAt(above) * part) / 65536 * 1023;
}

// HDR's transform: the degamma's points on sRGB's curve carried on, and the regamma's PQ, within a
// code of ten bits of what it should be at every light.
void hdr(double headroom, double peak) {
  namespace shown = desktop::display::color;
  auto color =
      pipeColor({Curve::Kind::kExtendedSrgb, {}, headroom}, {}, {Curve::Kind::kPq, {}, peak});
  check("HDR's transform is held", color.has_value());
  if (!color) {
    return;
  }
  checkValue("its second LUT is in the logarithmic mode", color->gammaMode(),
             kPreCscGamma | kPostCscGamma | kGammaLogarithmic);
  checkValue("one decodes to one", color->degamma[kDegammaPoints - 1], kDegammaOne);
  auto white = 1 / shown::headroomScale(headroom) * (kDegammaPoints - 1);
  auto below = static_cast<size_t>(white);
  auto between = std::lerp(double(color->degamma[below]), double(color->degamma[below + 1]),
                           white - double(below)) /
                 kDegammaOne;
  check("ordinary white decodes to its share of the brightest",
        std::fabs(between * headroom - 1) < 0.002);

  auto points = logarithmicPoints();
  check("the logarithmic LUT has 510 points",
        (points.size() == kLogarithmicPoints) && (color->gamma.size() == 2 * kLogarithmicPoints));
  check("which rise from 0 to below 1", std::is_sorted(points.begin(), points.end()) &&
                                            (points.front() == 0) && (points.back() < 1));
  auto worst = 0.0;
  for (int code = 0; code <= 10230; ++code) {
    auto light = shown::pqDecode(code / 10230.0) / peak;
    if (light <= 1) {
      worst = std::max(worst, std::fabs(interpolated(*color, points, light) - code / 10.0));
    }
  }
  if (worst > 1) {
    printf("PQ up to %.0f cd/m² is %.3f codes out at worst\n", peak, worst);
    ++failures;
  }
  checkValue("the brightest", color->gammaMaximum,
             static_cast<uint32_t>(std::lround(shown::pqEncode(peak) * 65536)));
}
} // namespace

int main() {
  // Hyprland's identity matrix on the XPS 13, as xe wrote it (the VRR capture's PIPE_CSC_COEFF_*):
  // ones are 0x7800 and zeros 0x3000.
  checkValue("one", coefficient(1.0), 0x7800);
  checkValue("zero", coefficient(0.0), 0x3000);
  checkValue("minus one", coefficient(-1.0), 0xf800);
  checkValue("a half", coefficient(0.5), 0x0800);
  checkValue("two", coefficient(2.0), 0x6800);
  check("the largest magnitude stays below four", decoded(coefficient(3.9999)) < 4.0);

  // Each exponent's window holds a value to within half its last place.
  for (double value : {0.01, 0.1, 0.2, 0.3, 0.45, 0.6, 0.9, 1.3, 1.9, 2.5, 3.7, -0.07, -1.6}) {
    auto code = coefficient(value);
    auto place = std::fabs(value) < 0.125  ? std::ldexp(1, -12)
                 : std::fabs(value) < 0.25 ? std::ldexp(1, -11)
                 : std::fabs(value) < 0.5  ? std::ldexp(1, -10)
                 : std::fabs(value) < 1    ? std::ldexp(1, -9)
                 : std::fabs(value) < 2    ? std::ldexp(1, -8)
                                           : std::ldexp(1, -7);
    if (std::fabs(decoded(code) - value) > place / 2 + 1e-12) {
      printf("%f coded %04x reads back as %f\n", value, code, decoded(code));
      ++failures;
    }
  }

  // Post-offsets: 16/255 is what Linux's limited range adds (ILK_CSC_POSTOFF_LIMITED_RANGE).
  checkValue("16/255", offset(16.0 / 255), (16 * (1 << 12) / 255) & 0x1fff);
  checkValue("a half", offset(0.5), 0x0800);
  checkValue("minus a half", offset(-0.5), 0x1800);
  checkValue("one is held below one", offset(1.0), 0x0fff);
  checkValue("minus two is held at minus one", offset(-2.0), 0x1000);

  // An identity transform's matrix is Hyprland's, row by row.
  const std::vector<float> unit = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  auto plain = pipeColor(srgb(), unit, srgb());
  check("an identity transform is held", plain.has_value());
  if (plain) {
    checkValue("RY GY", uint32_t{plain->coefficients[0]} << 16 | plain->coefficients[1],
               0x78003000);
    checkValue("BY", uint32_t{plain->coefficients[2]} << 16, 0x30000000);
    checkValue("RU GU", uint32_t{plain->coefficients[3]} << 16 | plain->coefficients[4],
               0x30007800);
    checkValue("RV GV", uint32_t{plain->coefficients[6]} << 16 | plain->coefficients[7],
               0x30003000);
    checkValue("BV", uint32_t{plain->coefficients[8]} << 16, 0x78000000);
    checkValue("the CSC is on", plain->cscMode(), kCscEnable);
    checkValue("both LUTs are on, the second in 10-bit mode", plain->gammaMode(),
               kPreCscGamma | kPostCscGamma | kGamma10Bit);

    // sRGB decoded: 0 and 1 at the ends, the two past 1 held at 1, and the middle in 3.24.
    check("the degamma has 131 entries", plain->degamma.size() == kDegammaEntries);
    checkValue("the degamma starts at 0", plain->degamma[0], 0);
    checkValue("the degamma reaches 1", plain->degamma[kDegammaPoints - 1], kDegammaOne);
    checkValue("the degamma holds 3 at 1", plain->degamma[kDegammaPoints], kDegammaOne);
    checkValue("the degamma holds 7 at 1", plain->degamma[kDegammaPoints + 1], kDegammaOne);
    check("the degamma's middle is sRGB's 0.5",
          std::fabs(plain->degamma[64] / double(kDegammaOne) - 0.21404) < 1e-4);

    // sRGB encoded into 1024 ten-bit points, every channel alike.
    check("the gamma has 1024 points", plain->gamma.size() == kGammaPoints);
    checkValue("the gamma starts at 0", plain->gamma[0], 0);
    checkValue("the gamma ends at 1023 in each channel", plain->gamma[kGammaPoints - 1],
               0x3fffffff);
    auto middle = plain->gamma[512];
    check("the gamma's channels agree",
          ((middle >> 20) == ((middle >> 10) & 0x3ff)) && ((middle >> 20) == (middle & 0x3ff)));
    check("the gamma encodes a half of light past 0.7",
          std::fabs((middle & 0x3ff) / 1023.0 - desktop::display::color::srgbEncode(512.0 / 1023)) <
              1.0 / 1023);
  }

  // Nothing at all converts nothing.
  auto none = pipeColor(identity(), {}, identity());
  check("nothing is held", none.has_value());
  if (none) {
    check("nothing converts nothing", !none->converts());
    checkValue("nothing turns the LUTs off", none->gammaMode(), 0);
    checkValue("nothing turns the CSC off", none->cscMode(), 0);
  }

  // A regamma table, as a profile's response with its calibration gives it: each channel its own.
  Curve table{Curve::Kind::kTable, {0, 65535, 0, 32768, 0, 16384}, 0};
  auto tabled = pipeColor(srgb(), unit, table);
  check("a regamma table is held", tabled.has_value());
  if (tabled) {
    auto last = tabled->gamma[kGammaPoints - 1];
    checkValue("red ends at 1", last >> 20, 1023);
    checkValue("green ends at a half", (last >> 10) & 0x3ff, 512);
    checkValue("blue ends at a quarter", last & 0x3ff, 256);
    checkValue("red is linear between", tabled->gamma[511] >> 20, 511);
  }

  // A degamma table is held only where its channels agree.
  Curve same{Curve::Kind::kTable, {0, 65535, 0, 65535, 0, 65535}, 0};
  auto shared = pipeColor(same, {}, identity());
  check("a degamma table alike in every channel is held", shared.has_value());
  if (shared) {
    checkValue("its middle is a half", shared->degamma[64], kDegammaOne / 2);
    checkValue("only the degamma is on", shared->gammaMode(), kPreCscGamma);
  }
  check("a degamma table whose channels differ is refused", !pipeColor(table, {}, identity()));

  // HDR on a dim display, a usual one and the brightest PQ encodes.
  hdr(300 / 203.0, 300);
  hdr(1000 / 203.0, 1000);
  hdr(10000 / 80.0, 10000);

  // What Output.setColor refuses.
  check("PQ is no degamma", !pipeColor({Curve::Kind::kPq, {}, 1000}, {}, srgb()));
  check("sRGB carried on is no regamma",
        !pipeColor(srgb(), {}, {Curve::Kind::kExtendedSrgb, {}, 5}));
  check("a headroom past 128 is refused",
        !pipeColor({Curve::Kind::kExtendedSrgb, {}, 129}, {}, identity()));
  check("a peak that is not a number is refused",
        !pipeColor(srgb(), {}, {Curve::Kind::kPq, {}, std::numeric_limits<double>::quiet_NaN()}));
  check("a matrix of nine numbers is refused",
        !pipeColor(srgb(), std::vector<float>(9, 0.0f), srgb()));
  auto huge = unit;
  huge[5] = 4.0f;
  check("a coefficient of four is refused", !pipeColor(srgb(), huge, srgb()));
  auto missing = unit;
  missing[0] = std::numeric_limits<float>::quiet_NaN();
  check("a number that is not one is refused", !pipeColor(srgb(), missing, srgb()));
  check("a table of one point is refused",
        !pipeColor(srgb(), unit, Curve{Curve::Kind::kTable, {0, 0, 0}, 0}));
  check("a table that does not divide in three is refused",
        !pipeColor(srgb(), unit, Curve{Curve::Kind::kTable, {0, 1, 2, 3}, 0}));

  if (failures) {
    printf("%d failure(s)\n", failures);
    return 1;
  }
  printf("Intel pipe color: all checks passed\n");
  return 0;
}
