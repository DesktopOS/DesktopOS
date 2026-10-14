/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
// drawing::Text on the build machine, over the tree's fonts: lookup by family, shaping, the
// unshaped single characters a terminal draws and their fallback, and metrics. See README.md#text.
#include "include/core/SkSurface.h"
#include <cstdio>
#include <drawing/text.h>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

// Pixels `draw` changes on a white canvas.
template <typename Draw> int inked(Draw draw) {
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(200, 40));
  surface->getCanvas()->clear(SK_ColorWHITE);
  draw(*surface->getCanvas());
  SkPixmap pixels;
  int count = 0;
  if (surface->peekPixels(&pixels)) {
    for (int y = 0; y < 40; ++y) {
      for (int x = 0; x < 200; ++x) {
        count += pixels.getColor(x, y) != SK_ColorWHITE;
      }
    }
  }
  return count;
}
} // namespace

int main() {
  using desktop::drawing::Text;

  auto sans = Text::open("Noto Sans", false, 20);
  auto bold = Text::open("Noto Sans", true, 20);
  auto mono = Text::open("JetBrainsMono Nerd Font Mono", false, 20);
  check("Noto Sans opens", sans != nullptr);
  check("its bold opens", bold != nullptr);
  check("the monospace family opens by its typographic name", mono != nullptr);
  check("an absent family does not", Text::open("No Such Family", false, 20) == nullptr);
  if (!sans || !bold || !mono) {
    return 1;
  }

  // Shaping: kerning narrows AV, and drawing moves the pen by what measuring says.
  check("A is kerned against V", sans->measure("AV") < sans->measure("AH"));
  check("bold is wider", bold->measure("Workspace") > sans->measure("Workspace"));
  int pen = 0;
  inked([&](SkCanvas &canvas) { pen = sans->draw(canvas, "Hello", 3, 30, SK_ColorBLACK); });
  check("drawing returns where measuring ends", pen == 3 + sans->measure("Hello"));
  check("text inks pixels",
        inked([&](SkCanvas &canvas) { sans->draw(canvas, "Hello", 0, 30, SK_ColorBLACK); }) > 50);

  // A character Noto Sans lacks, shaped in a string and drawn alone, comes from the Nerd Font.
  check("a missing character in a string falls back",
        inked([&](SkCanvas &canvas) { sans->draw(canvas, "\xee\x82\xb0", 0, 30, SK_ColorBLACK); }) >
            20);
  check("and alone, as a terminal cell", inked([&](SkCanvas &canvas) {
                                           sans->draw(canvas, char32_t{0xe0b0}, 0, 30,
                                                      SK_ColorBLACK);
                                         }) > 20);

  // Metrics: whole pixels, a line holds its ink, and a monospaced cell is every character's
  // advance.
  const auto &metrics = mono->metrics();
  check("the line holds the ink", metrics.lineHeight >= metrics.ascent + metrics.descent);
  check("a cell is a character's advance",
        static_cast<int32_t>(metrics.advance) == mono->measure("W") &&
            mono->measure("WWWW") == 4 * mono->measure("i"));
  check("a figure's ink is below the ascent",
        bold->inkTop('0') > 0 && bold->inkTop('0') <= static_cast<int32_t>(metrics.ascent));

  if (failures) {
    std::fprintf(stderr, "%d text check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
