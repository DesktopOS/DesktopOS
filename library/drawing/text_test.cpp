/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// drawing::Text on the build machine, over the tree's fonts: lookup by family, shaping, the
// unshaped single characters a terminal draws and their fallback, and metrics. See README.md#text.
#include "include/core/SkSurface.h"
#include <cstdio>
#include <cstdlib>
#include <drawing/text.h>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

// Pixels `draw` makes neither white nor gray: color, which black text on white never has.
template <typename Draw> int colored(Draw draw) {
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(200, 40));
  surface->getCanvas()->clear(SK_ColorWHITE);
  draw(*surface->getCanvas());
  SkPixmap pixels;
  int count = 0;
  if (surface->peekPixels(&pixels)) {
    for (int y = 0; y < 40; ++y) {
      for (int x = 0; x < 200; ++x) {
        auto color = pixels.getColor(x, y);
        count +=
            SkColorGetR(color) != SkColorGetG(color) || SkColorGetG(color) != SkColorGetB(color);
      }
    }
  }
  return count;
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

// How far `draw` takes a canvas of `behind` from it, summed over the green channel.
template <typename Draw> int changed(SkColor behind, Draw draw) {
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(200, 40));
  surface->getCanvas()->clear(behind);
  draw(*surface->getCanvas());
  SkPixmap pixels;
  int sum = 0;
  if (surface->peekPixels(&pixels)) {
    for (int y = 0; y < 40; ++y) {
      for (int x = 0; x < 200; ++x) {
        sum += std::abs(static_cast<int>(SkColorGetG(pixels.getColor(x, y))) -
                        static_cast<int>(SkColorGetG(behind)));
      }
    }
  }
  return sum;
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

  // Glyphs' coverage is corrected for the text's color. Without that, white on black and black on
  // white would change their canvases by the same amount.
  auto small = Text::open("Noto Sans", false, 13);
  auto line = [&](SkColor color) {
    return [&, color](SkCanvas &canvas) { small->draw(canvas, "Hello, World", 0, 30, color); };
  };
  check("light text is given more coverage than dark",
        small && changed(SK_ColorBLACK, line(SK_ColorWHITE)) >
                     changed(SK_ColorWHITE, line(SK_ColorBLACK)) * 21 / 20);

  // Tabular figures share one width: Caladea's own from its tnum feature, and Arimo's, which has no
  // tnum, by its 1s not being kerned together. Letters are still kerned.
  using desktop::drawing::Figures;
  auto caladea = Text::open("Caladea", false, 20);
  auto caladeaTabular = Text::open("Caladea", false, 20, Figures::Tabular);
  auto arimo = Text::open("Arimo", false, 20);
  auto arimoTabular = Text::open("Arimo", false, 20, Figures::Tabular);
  auto sansTabular = Text::open("Noto Sans", false, 20, Figures::Tabular);
  if (caladea && caladeaTabular && arimo && arimoTabular && sansTabular) {
    check("Caladea's default figures differ in width",
          caladea->measure("1") < caladea->measure("0"));
    check("its tabular figures do not",
          caladeaTabular->measure("11:11") == caladeaTabular->measure("00:00"));
    check("Arimo kerns 1 against 1", arimo->measure("1111") < arimo->measure("0000"));
    check("but not tabular",
          arimoTabular->measure("1 111 KB") == arimoTabular->measure("0 000 KB"));
    check("tabular text still kerns letters",
          sansTabular->measure("AV") < sansTabular->measure("AH"));
  } else {
    check("Caladea and Arimo open", false);
  }

  // A character Noto Sans lacks, shaped in a string and drawn alone, comes from another font.
  check("a missing character in a string falls back",
        inked([&](SkCanvas &canvas) { sans->draw(canvas, "\xee\x82\xb0", 0, 30, SK_ColorBLACK); }) >
            20);
  check("and alone, as a terminal cell", inked([&](SkCanvas &canvas) {
                                           sans->draw(canvas, char32_t{0xe0b0}, 0, 30,
                                                      SK_ColorBLACK);
                                         }) > 20);

  // What a font covers is drawn without looking in another: not a character it lacks, nor one it
  // has that asks for emoji presentation. A joiner is no character to draw.
  check("a font covers the characters it has", sans->covers("") && sans->covers("Señor, Ελλάς…"));
  check("and not those it lacks", !sans->covers("日本語") && !sans->covers("ab\xee\x82\xb0"));
  check("a joiner asks for no other font", sans->covers("a\xe2\x80\x8d"
                                                        "b"));
  check("an emoji presentation selector does", !sans->covers("1\xef\xb8\x8f"));

  // Emoji come from the color font, whichever font the text asked for: shaped in a string, and
  // alone, as a terminal cell draws one.
  check("the emoji font is installed under its family",
        Text::open("Noto Color Emoji", false, 20) != nullptr);
  check("an emoji in a string is drawn in color", colored([&](SkCanvas &canvas) {
                                                    sans->draw(canvas,
                                                               "a\xf0\x9f\x98\x80"
                                                               "b",
                                                               0, 30, SK_ColorBLACK);
                                                  }) > 50);
  check("and alone", colored([&](SkCanvas &canvas) {
                       mono->draw(canvas, char32_t{0x1f600}, 0, 30, SK_ColorBLACK);
                     }) > 50);

  // A sequence joined by zero-width joiners is one cluster in one font, so the emoji font's
  // ligature draws the family as one picture rather than its three members.
  check("a joined emoji sequence is drawn as one",
        sans->measure("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7") <
            2 * sans->measure("\xf0\x9f\x91\xa8"));
  // An emoji presentation selector asks for color even for a character the text font has.
  check("an emoji presentation selector draws in color",
        colored([&](SkCanvas &canvas) {
          sans->draw(canvas, "\xe2\x98\xba\xef\xb8\x8f", 0, 30, SK_ColorBLACK);
        }) > 50);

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
