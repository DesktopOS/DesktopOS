/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SDK user interface fixture
 *   Desktop Test Suite
 **********************************************************/
#include "include/core/SkCanvas.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <cstdio>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <ui/paint.h>

// A program built against the SDK that uses libui and Skia the way an application does, without a
// window: it lays out a button, paints it into a raster surface, and checks that something other
// than the face color was drawn. Exits 0 when it was, and otherwise with the step that failed,
// which the suite reports. See useBundles in testsuite.cpp.
//
// main is an ordinary hosted main: the SDK compiles hosted, unlike the tree. See library/sdk.md.
int main() {
  const desktop::ui::Appearance appearance;
  desktop::ui::Fonts fonts;
  if (!fonts.open(appearance)) {
    std::fprintf(stderr, "UiFixture: the UI font did not open.\n");
    return 2;
  }
  auto *faces = fonts.at(120);
  if (!faces) {
    std::fprintf(stderr, "UiFixture: the faces could not be sized.\n");
    return 3;
  }

  desktop::ui::Tree tree;
  tree.measure([faces](std::string_view text) { return faces->measure(text); });
  tree.update(desktop::ui::column("root", {desktop::ui::button("ok", "OK", {})}));
  tree.layout(160, 80);

  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(160, 80));
  if (!surface) {
    std::fprintf(stderr, "UiFixture: no raster surface.\n");
    return 4;
  }
  if (!desktop::ui::paint(*surface->getCanvas(), tree, *faces, desktop::ui::Pictures{},
                          appearance.colors)) {
    std::fprintf(stderr, "UiFixture: painting failed.\n");
    return 5;
  }

  SkPixmap pixels;
  if (!surface->peekPixels(&pixels)) {
    return 6;
  }
  const SkColor face = desktop::drawing::opaque(appearance.colors.face);
  int drawn = 0;
  for (int y = 0; y < pixels.height(); ++y) {
    for (int x = 0; x < pixels.width(); ++x) {
      drawn += pixels.getColor(x, y) != face;
    }
  }
  if (drawn == 0) {
    std::fprintf(stderr, "UiFixture: the button drew nothing.\n");
    return 7;
  }
  return 0;
}
