/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window color description tests
 *   Desktop Compositor
 **********************************************************/
#include <cmath>
#include <cstdio>

#include "description.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkSurface.h"

using namespace desktop::compositor::description;
using namespace desktop::display::color;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// One pixel of `from` drawn onto a canvas in `to`, read back as 8-bit red, green and blue.
std::array<int, 3> drawn(uint8_t red, uint8_t green, uint8_t blue, sk_sp<SkColorSpace> from,
                         sk_sp<SkColorSpace> to) {
  SkBitmap source;
  source.allocPixels(SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kOpaque_SkAlphaType, from));
  *source.getAddr32(0, 0) =
      (uint32_t{0xff} << 24) | (uint32_t{blue} << 16) | (uint32_t{green} << 8) | red;
  source.setImmutable();
  auto surface = SkSurfaces::Raster(
      SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kOpaque_SkAlphaType, std::move(to)));
  surface->getCanvas()->drawImage(source.asImage(), 0, 0);
  uint32_t pixel = 0;
  surface->readPixels(SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kOpaque_SkAlphaType), &pixel,
                      4, 0, 0);
  return {static_cast<int>(pixel & 0xff), static_cast<int>((pixel >> 8) & 0xff),
          static_cast<int>((pixel >> 16) & 0xff)};
}

// Whether two color spaces have the same curve and matrices within a thousandth: ours adapt
// white with slightly other constants than skcms's named ones.
bool similar(const SkColorSpace *a, const SkColorSpace *b) {
  if (!a || !b) {
    return false;
  }
  skcms_Matrix3x3 first, second;
  a->toXYZD50(&first);
  b->toXYZD50(&second);
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      if (std::abs(first.vals[row][column] - second.vals[row][column]) > 1e-3) {
        return false;
      }
    }
  }
  return a->transferFnHash() == b->transferFnHash();
}

bool within(const std::array<int, 3> &got, const std::array<int, 3> &expected, int levels) {
  for (size_t at = 0; at < 3; ++at) {
    if (std::abs(got[at] - expected[at]) > levels) {
      return false;
    }
  }
  return true;
}
} // namespace

int main() {
  auto srgb = SkColorSpace::MakeSRGB();
  check("a window that says nothing is sRGB, which is null",
        colorSpaceOf({}, nullptr) == std::optional<sk_sp<SkColorSpace>>(nullptr));

  Description p3;
  p3.named = Named::kDisplayP3;
  auto p3Space = colorSpaceOf(p3, nullptr);
  check("Display P3 is a color space", p3Space && *p3Space && !(*p3Space)->isSRGB());

  Description preferred;
  preferred.preferred = true;
  check("the preferred description is the output's",
        colorSpaceOf(preferred, p3Space.value_or(nullptr)) == p3Space);
  check("an sRGB output's preferred description is null",
        colorSpaceOf(preferred, srgb) == std::optional<sk_sp<SkColorSpace>>(nullptr));

  Description custom;
  custom.custom = kDisplayP3;
  auto customSpace = colorSpaceOf(custom, nullptr);
  check("Display P3's chromaticities give its space",
        customSpace && *customSpace && similar(customSpace->get(), p3Space->get()));
  custom.custom->white = {0.6, 0.3};
  check("chromaticities that are no display's are refused", !colorSpaceOf(custom, nullptr));

  Description parametric;
  parametric.transfer = Description::Transfer::kParametric;
  parametric.parameters = {2.2f, 1, 0, 0, 0, 0, 0};
  auto gamma = colorSpaceOf(parametric, nullptr);
  check("a gamma of 2.2 as parameters is a color space", gamma && *gamma);
  parametric.parameters[0] = NAN;
  check("parameters that are not finite are refused", !colorSpaceOf(parametric, nullptr));
  parametric.parameters = {0, 0, 0, 0, 0, 0, 0};
  check("a curve with no inverse is refused", !colorSpaceOf(parametric, nullptr));

  // A Display P3 window's color inside sRGB's gamut is converted, and one outside it clipped.
  // sRGB's pure red is Display P3's (234, 51, 35).
  check("Display P3's (234, 51, 35) is sRGB's red",
        within(drawn(234, 51, 35, *p3Space, srgb), {255, 0, 0}, 2));
  check("an sRGB window on an sRGB canvas is unchanged",
        drawn(200, 100, 50, nullptr, srgb) == std::array<int, 3>{200, 100, 50});
  check("Display P3's own green is clipped to sRGB's",
        within(drawn(0, 255, 0, *p3Space, srgb), {0, 255, 0}, 1));

  // An output composing in its display's space: sRGB's red on a Display P3 display is the display's
  // (234, 51, 35); warmed, its blue and green are lowered.
  Characterization display{Source::kChosen, Named::kDisplayP3, kDisplayP3};
  auto onDisplay = displaySpaceOf(display, {1, 1, 1});
  check("a Display P3 display composes in Display P3", similar(onDisplay.get(), p3Space->get()));
  check("sRGB's red is the display's (234, 51, 35)",
        within(drawn(255, 0, 0, nullptr, onDisplay), {234, 51, 35}, 2));
  check("an sRGB display with the night light off needs nothing",
        !displaySpaceOf(Characterization{}, {1, 1, 1}));
  auto warm = displaySpaceOf(Characterization{}, nightGains(kSrgb, 3400));
  check("an sRGB display warmed composes in a warmed space", warm != nullptr);
  auto white = drawn(255, 255, 255, nullptr, warm);
  check("warmed, white keeps its red and loses blue more than green",
        (white[0] >= 254) && (white[1] < 250) && (white[2] < white[1]));

  if (failures) {
    printf("%d description check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
