/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window color description tests
 *   Desktop Compositor
 **********************************************************/
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <drawing/cube.h>
#include <vector>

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
  auto linear = p3;
  linear.transfer = Description::Transfer::kLinear;
  auto preferredLinear = preferred;
  preferredLinear.transfer = Description::Transfer::kLinear;
  check("its primaries go with other curves",
        SkColorSpace::Equals(colorSpaceOf(preferredLinear, p3Space.value_or(nullptr))->get(),
                             colorSpaceOf(linear, nullptr)->get()));
  check("and are sRGB's on an sRGB output",
        (*colorSpaceOf(preferredLinear, nullptr))->gammaIsLinear());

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

  // PQ and HLG are color spaces whose white is the reference white, and how much brighter they get
  // is what they say, or what BT.2408 has HDR be.
  Description pq;
  pq.named = Named::kBt2020;
  pq.transfer = Description::Transfer::kPq;
  auto pqSpace = colorSpaceOf(pq, nullptr);
  check("PQ is a color space", pqSpace && *pqSpace);
  check("PQ's code for 203 cd/m² is white",
        within(drawn(148, 148, 148, *pqSpace, srgb), {255, 255, 255}, 2));
  check("HDR reaches 1000 cd/m² where it does not say",
        std::abs(brightestOf(pq) - 1000.0f / 203) < 1e-3f);
  auto dimmer = pq;
  dimmer.referenceWhite = 100;
  dimmer.peak = 400;
  check("and what it says where it does", std::abs(brightestOf(dimmer) - 4) < 1e-3f);
  check("a dimmer reference white is a color space of its own",
        !SkColorSpace::Equals(colorSpaceOf(dimmer, nullptr)->get(), pqSpace->get()));
  dimmer.peak = 50;
  check("a peak below the white is no brighter than it", brightestOf(dimmer) == 1);
  auto hlg = pq;
  hlg.transfer = Description::Transfer::kHlg;
  auto hlgSpace = colorSpaceOf(hlg, nullptr);
  check("HLG's 75% is white",
        hlgSpace && within(drawn(191, 191, 191, *hlgSpace, srgb), {255, 255, 255}, 3));
  check("an ordinary window gets no brighter than its white", brightestOf(p3) == 1);
  for (auto luminance : {-1.0f, 0.5f, 10001.0f, NAN, INFINITY}) {
    auto wrong = pq;
    wrong.peak = luminance;
    check("a peak that is none is refused", !colorSpaceOf(wrong, nullptr));
    wrong = hlg;
    wrong.referenceWhite = luminance;
    check("a reference white that is none is refused", !colorSpaceOf(wrong, nullptr));
  }

  // An output lit in HDR, its white at 203 cd/m² and its brightest at 1000: an ordinary window's
  // values are divided by one number, which keeps what they blend to, and the brightest is one.
  auto headroom = 1000.0 / 203;
  auto hdr = hdrSpaceOf(kDisplayP3, headroom);
  check("an output in HDR has a composition space", hdr != nullptr);
  auto scaled = [&](int code) {
    return static_cast<int>(std::lround(code / headroomScale(headroom)));
  };
  for (auto code : {uint8_t{255}, uint8_t{128}, uint8_t{40}, uint8_t{4}}) {
    auto expected = scaled(code);
    check("an ordinary window's gray is its own divided by the scale",
          within(drawn(code, code, code, nullptr, hdr), {expected, expected, expected}, 1));
  }
  check("so is a color in the display's own primaries",
        within(drawn(234, 51, 35, *p3Space, hdr), {scaled(234), scaled(51), scaled(35)}, 1));
  check("PQ's 203 cd/m² is as bright as an ordinary window's white",
        within(drawn(148, 148, 148, *pqSpace, hdr), {scaled(255), scaled(255), scaled(255)}, 2));
  check("and its 1000 cd/m² the brightest there is",
        within(drawn(192, 192, 192, *pqSpace, hdr), {255, 255, 255}, 2));
  check("no headroom leaves the display's own space",
        similar(hdrSpaceOf(kDisplayP3, 1).get(), p3Space->get()));
  Characterization panel;
  panel.primaries = kDisplayP3;
  check("a panel with room above white composes as an output in HDR of its primaries does",
        similar(displaySpaceOf(panel, {1, 1, 1}, headroom).get(), hdr.get()));

  // A window drawn for that output describes itself as what it composes in, and one drawn for
  // another headroom keeps its light.
  auto extended = preferred;
  extended.transfer = Description::Transfer::kExtendedSrgb;
  extended.headroom = static_cast<float>(headroom);
  auto extendedSpace = colorSpaceOf(extended, p3Space.value_or(nullptr));
  check("the extended curve in the preferred primaries is what an output in HDR composes in",
        extendedSpace && similar(extendedSpace->get(), hdr.get()));
  check("and gets as bright as it says", brightestOf(extended) == extended.headroom);
  extended.headroom = 2;
  auto twice = colorSpaceOf(extended, p3Space.value_or(nullptr));
  auto white255 = static_cast<int>(std::lround(255 / headroomScale(2)));
  check("white at another headroom is as bright as an ordinary window's",
        twice && within(drawn(white255, white255, white255, *twice, hdr),
                        {scaled(255), scaled(255), scaled(255)}, 2));
  for (auto wrong : {0.0f, 0.5f, 126.0f, NAN, INFINITY}) {
    extended.headroom = wrong;
    check("a headroom that is none is refused", !colorSpaceOf(extended, nullptr));
  }

  // The table the CPU converts a film with gives what drawing it does.
  auto compare = [&](const char *what, sk_sp<SkColorSpace> from, sk_sp<SkColorFilter> filter,
                     sk_sp<SkColorSpace> to) {
    auto cube = desktop::drawing::Cube::make(from, filter, to);
    check("a conversion has a table", cube != nullptr);
    std::vector<uint32_t> pixels;
    for (uint32_t level = 0; level < 256; ++level) {
      pixels.push_back(0xff000000u | (level * 0x10101u));
    }
    for (uint32_t color = 0; color < (1u << 24); color += 4099) {
      pixels.push_back(0xff000000u | color);
    }
    auto width = static_cast<int>(pixels.size());
    std::vector<uint32_t> drawnPixels(pixels.size());
    auto described = [&](const sk_sp<SkColorSpace> &space) {
      return SkImageInfo::Make(width, 1, kBGRA_8888_SkColorType, kOpaque_SkAlphaType,
                               space ? space : SkColorSpace::MakeSRGB());
    };
    auto bytes = pixels.size() * sizeof(uint32_t);
    auto surface = SkSurfaces::WrapPixels(described(to), drawnPixels.data(), bytes);
    SkPaint paint;
    paint.setColorFilter(filter);
    surface->getCanvas()->drawImage(
        SkImages::RasterFromPixmapCopy(SkPixmap(described(from), pixels.data(), bytes)), 0, 0,
        SkSamplingOptions(), &paint);
    cube->apply(pixels.data(), pixels.size());
    int grays = 0;
    double total = 0;
    for (size_t index = 0; index < pixels.size(); ++index) {
      for (auto shift : {0, 8, 16}) {
        auto off = std::abs(static_cast<int>((pixels[index] >> shift) & 0xff) -
                            static_cast<int>((drawnPixels[index] >> shift) & 0xff));
        grays = std::max(grays, index < 256 ? off : 0);
        total += off;
      }
    }
    // Where a component leaves the output's gamut between two of the table's colors, one near zero
    // is several levels out.
    check(what, (grays <= 1) && (total / static_cast<double>(pixels.size() * 3) < 0.5));
  };
  auto wide = Description{};
  wide.named = Named::kBt2020;
  auto usual = desktop::drawing::toneMap(brightestOf(pq));
  compare("BT.2020 by table", *colorSpaceOf(wide, nullptr), nullptr, nullptr);
  compare("PQ by table", *pqSpace, usual, nullptr);
  compare("PQ by table, on a Display P3 display", *pqSpace, usual, onDisplay);
  compare("HLG by table", *hlgSpace, usual, nullptr);

  if (failures) {
    printf("%d description check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
