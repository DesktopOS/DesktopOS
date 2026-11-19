/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display color block tests
 *   Desktop Drivers
 **********************************************************/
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

  if (failures) {
    printf("%d color block check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
