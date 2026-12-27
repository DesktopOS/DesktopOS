/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tone mapping test
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <drawing/tone.h>

// Draws pixels coded in PQ and HLG onto an sRGB canvas through the tone mapping filter, on the
// build machine's processor. What a light should come to is worked out from ITU-R BT.2390's
// curve by hand rather than with the code tested.
namespace {
using desktop::drawing::toneMap;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    printf("FAILED: %s\n", what);
    ++failures;
  }
}

using Color = std::array<float, 3>;

// SMPTE ST 2084's code for a light in cd/m².
float pq(double light) {
  auto power = std::pow(light / 10000, 2610.0 / 16384);
  return static_cast<float>(
      std::pow((3424.0 / 4096 + 2413.0 / 128 * power) / (1 + 2392.0 / 128 * power), 2523.0 / 32));
}

sk_sp<SkColorSpace> bt2020(const skcms_TransferFunction &curve) {
  return SkColorSpace::MakeRGB(curve, SkNamedGamut::kRec2020);
}

// A pixel coded `code` in `space`, as it comes out on an sRGB canvas, filtered for `peak`.
std::array<int, 3> drawn(Color code, const sk_sp<SkColorSpace> &space, float peak) {
  float texel[4] = {code[0], code[1], code[2], 1};
  SkPixmap from(SkImageInfo::Make(1, 1, kRGBA_F32_SkColorType, kOpaque_SkAlphaType, space), texel,
                sizeof(texel));
  uint32_t into = 0;
  auto surface =
      SkSurfaces::WrapPixels(SkImageInfo::Make(1, 1, kBGRA_8888_SkColorType, kOpaque_SkAlphaType,
                                               SkColorSpace::MakeSRGB()),
                             &into, sizeof(into));
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  paint.setColorFilter(toneMap(peak));
  surface->getCanvas()->drawImage(SkImages::RasterFromPixmapCopy(from), 0, 0, SkSamplingOptions(),
                                  &paint);
  return {static_cast<int>((into >> 16) & 0xff), static_cast<int>((into >> 8) & 0xff),
          static_cast<int>(into & 0xff)};
}

int gray(double light, float peak = 1000 / desktop::drawing::kReferenceWhite) {
  auto code = pq(light);
  auto color = drawn({code, code, code}, bt2020(SkNamedTransferFn::kPQ), peak);
  check("a gray stays gray",
        std::abs(color[0] - color[1]) <= 1 && std::abs(color[1] - color[2]) <= 1);
  return color[1];
}

// sRGB's level for a share of white's light.
int level(double share) {
  auto code = share <= 0.0031308 ? share * 12.92 : 1.055 * std::pow(share, 1 / 2.4) - 0.055;
  return static_cast<int>(std::lround(code * 255));
}

bool near(int a, int b, int within = 1) { return std::abs(a - b) <= within; }
} // namespace

int main() {
  check("nothing brighter than white needs no filter", !toneMap(1) && !toneMap(0) && !toneMap(NAN));
  check("the filter compiles", toneMap(4) != nullptr);

  check("black is black", gray(0) == 0);
  check("10 cd/m² keeps its light", near(gray(10), level(10 / 203.0)));
  check("50 cd/m² keeps its light", near(gray(50), level(50 / 203.0)));
  // The knee for 1000 cd/m² is near 90; the reference white comes to a PQ code of 0.556, 161
  // cd/m².
  check("the reference white is rolled off to 161 cd/m²", near(gray(203), level(161 / 203.0), 2));
  check("the peak is white", gray(1000) == 255);
  check("and so is anything past it", gray(4000) == 255);
  check("a dimmer peak leaves white brighter", gray(203, 2) > gray(203) + 5);
  auto last = 0;
  for (double light = 1; light < 1000; light *= 1.25) {
    auto now = gray(light);
    check("more light is never darker", now >= last);
    last = now;
  }

  // On a display that shows 1000 cd/m², with the reference white where an ordinary window's is.
  auto headroom = 1000 / desktop::drawing::kReferenceWhite;
  check("a display as bright as the peak needs no filter", !toneMap(headroom, headroom));
  auto brighter = [&](double light) {
    auto code = pq(light);
    float texel[4] = {code, code, code, 1};
    auto space = bt2020(SkNamedTransferFn::kPQ);
    SkPixmap from(SkImageInfo::Make(1, 1, kRGBA_F32_SkColorType, kOpaque_SkAlphaType, space), texel,
                  sizeof(texel));
    float into[4] = {};
    auto surface =
        SkSurfaces::WrapPixels(SkImageInfo::Make(1, 1, kRGBA_F32_SkColorType, kOpaque_SkAlphaType,
                                                 bt2020(SkNamedTransferFn::kLinear)),
                               into, sizeof(into));
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    paint.setColorFilter(toneMap(4000 / desktop::drawing::kReferenceWhite, headroom));
    surface->getCanvas()->drawImage(SkImages::RasterFromPixmapCopy(from), 0, 0, SkSamplingOptions(),
                                    &paint);
    return into[1] * desktop::drawing::kReferenceWhite;
  };
  check("it shows the reference white as it is", std::abs(brighter(203) - 203) < 4);
  check("and a peak of 4000 cd/m² at its own brightest", std::abs(brighter(4000) - 1000) < 20);
  check("with what is between them below it", brighter(1000) > 500 && brighter(1000) < 900);

  // Keeping white, with no more room than white, some and nearly all: what is up to white keeps its
  // light, and what is past it gets brighter up to the display's brightest and no further.
  for (auto room : {1.0f, 1.5f, 3.0f, 3.9f}) {
    auto kept = [&](float light) {
      float texel[4] = {light, light, light, 1};
      auto linear = bt2020(SkNamedTransferFn::kLinear);
      auto info = SkImageInfo::Make(1, 1, kRGBA_F32_SkColorType, kOpaque_SkAlphaType, linear);
      float into[4] = {};
      auto surface = SkSurfaces::WrapPixels(info, into, sizeof(into));
      SkPaint paint;
      paint.setBlendMode(SkBlendMode::kSrc);
      paint.setColorFilter(toneMap(4, room, true));
      surface->getCanvas()->drawImage(
          SkImages::RasterFromPixmapCopy(SkPixmap(info, texel, sizeof(texel))), 0, 0,
          SkSamplingOptions(), &paint);
      return into[1];
    };
    for (auto light : {0.01f, 0.2f, 0.5f, 0.9f, 1.0f}) {
      check("what is up to white is kept", std::abs(kept(light) - light) < 0.002f);
    }
    auto before = 1.0f;
    for (auto light = 1.0f; light <= 4; light += 0.125f) {
      auto now = kept(light);
      check("what is past it never gets darker", now >= before - 0.002f);
      check("nor brighter than the display or than it was", now <= std::min(light, room) + 0.01f);
      before = now;
    }
    check("and the peak is the display's brightest", std::abs(before - room) < 0.01f);
  }

  // HLG's 0.75 is the reference white on the 1000 cd/m² display it is graded for, and its 1 the
  // peak.
  auto hlg = bt2020(SkNamedTransferFn::kHLG);
  auto peak = 1000 / desktop::drawing::kReferenceWhite;
  auto white = drawn({0.75f, 0.75f, 0.75f}, hlg, peak);
  check("HLG's reference white comes to what PQ's does", near(white[1], gray(203), 2));
  check("HLG's peak is white", drawn({1, 1, 1}, hlg, peak) == std::array<int, 3>{255, 255, 255});

  // A color past the knee keeps the proportions of its light: sRGB's (1, 0.5, 0.25) at 600 cd/m²,
  // in BT.2020 by BT.2087's matrix.
  Color linear = {1, 0.5f, 0.25f};
  const float matrix[3][3] = {
      {0.6274f, 0.3293f, 0.0433f}, {0.0691f, 0.9195f, 0.0114f}, {0.0164f, 0.0880f, 0.8956f}};
  Color coded{};
  for (int row = 0; row < 3; ++row) {
    float light = 0;
    for (int column = 0; column < 3; ++column) {
      light += matrix[row][column] * linear[static_cast<size_t>(column)];
    }
    coded[static_cast<size_t>(row)] = pq(600 * light);
  }
  auto color = drawn(coded, bt2020(SkNamedTransferFn::kPQ), peak);
  auto decode = [](int level) { return std::pow((level / 255.0 + 0.055) / 1.055, 2.4); };
  check("a bright color keeps its hue",
        std::abs(decode(color[2]) / decode(color[1]) - 0.5) < 0.02 && color[1] > color[2]);

  if (failures) {
    printf("%d tone mapping check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
