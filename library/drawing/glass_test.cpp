/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Smoked glass tests
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <cstdlib>
#include <drawing/glass.h>
#include <stdio.h>

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

constexpr int kSize = 256;

// What a picture painted by `paint` looks like through the glass, at its own size.
template <typename Paint> SkBitmap seen(Paint paint, float sigma = 20) {
  auto info = SkImageInfo::MakeN32Premul(kSize, kSize, SkColorSpace::MakeSRGB());
  auto surface = SkSurfaces::Raster(info);
  paint(*surface->getCanvas());
  auto glass =
      desktop::drawing::smokedGlass(*surface->getCanvas(), surface->makeImageSnapshot(), sigma);
  SkBitmap bitmap;
  bitmap.allocPixels(info);
  check("the glass is made", glass != nullptr);
  if (glass) {
    check("smaller than what is behind it", glass->width() < kSize);
    SkCanvas canvas(bitmap);
    canvas.drawImageRect(glass, SkRect::MakeIWH(kSize, kSize),
                         SkSamplingOptions(SkFilterMode::kLinear));
  }
  return bitmap;
}

int brightest(SkColor color) {
  return static_cast<int>(std::max({SkColorGetR(color), SkColorGetG(color), SkColorGetB(color)}));
}

SkBitmap flat(SkColor color) {
  return seen([color](SkCanvas &canvas) { canvas.clear(color); });
}
} // namespace

int main() {
  const int limit = static_cast<int>(desktop::drawing::kGlassBrightest * 255 + 1.5f);

  auto white = flat(SK_ColorWHITE);
  auto middle = white.getColor(kSize / 2, kSize / 2);
  check("white is as bright as anything gets", std::abs(brightest(middle) - limit) <= 2);
  check("and stays gray", SkColorGetR(middle) == SkColorGetB(middle));
  check("to the edges, past which there is more of the same",
        std::abs(brightest(white.getColor(0, 0)) - brightest(middle)) <= 1);
  check("black stays black", brightest(flat(SK_ColorBLACK).getColor(9, 9)) == 0);

  auto shade = brightest(flat(0xff404040).getColor(9, 9));
  check("what is dark is darkened less", shade > 0x40 / 2 && shade < 0x40);

  // Every hue stays under the limit, which text over the glass relies on.
  for (SkColor color : {SK_ColorRED, SK_ColorGREEN, SK_ColorBLUE, SK_ColorYELLOW, SK_ColorCYAN,
                        SK_ColorMAGENTA, SkColorSetRGB(255, 240, 200)}) {
    check("no color is brighter", brightest(flat(color).getColor(9, 9)) <= limit + 1);
  }
  auto warm = flat(SkColorSetRGB(160, 120, 100)).getColor(9, 9);
  check("a color keeps its hue",
        SkColorGetR(warm) > SkColorGetG(warm) && SkColorGetG(warm) > SkColorGetB(warm));

  // Lines of text become a tone, and an edge a slope as wide as the blur.
  auto lines = seen([](SkCanvas &canvas) {
    canvas.clear(SK_ColorWHITE);
    SkPaint ink;
    for (int y = 0; y < kSize; y += 8) {
      canvas.drawRect(SkRect::MakeXYWH(0, static_cast<float>(y), kSize, 3), ink);
    }
  });
  int least = 255, most = 0;
  for (int y = kSize / 4; y < 3 * kSize / 4; ++y) {
    auto at = brightest(lines.getColor(kSize / 2, y));
    least = std::min(least, at);
    most = std::max(most, at);
  }
  check("nothing can be read through it", most - least <= 4);

  auto edge = seen([](SkCanvas &canvas) {
    canvas.clear(SK_ColorBLACK);
    SkPaint white;
    white.setColor(SK_ColorWHITE);
    canvas.drawRect(SkRect::MakeXYWH(kSize / 2, 0, kSize / 2, kSize), white);
  });
  auto across = [&](int x) { return brightest(edge.getColor(x, kSize / 2)); };
  check("an edge is a slope", across(kSize / 2 - 60) < 4 && across(kSize / 2 - 20) > 8 &&
                                  across(kSize / 2 + 20) < limit - 8 &&
                                  across(kSize / 2 + 62) > limit - 4);

  if (failures) {
    printf("%d thing(s) looked wrong through the glass.\n", failures);
    return 1;
  }
  printf("The glass behaved.\n");
  return 0;
}
