/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// Skia's text stack on the build machine, over the installed fonts and ICU's data: the font manager
// in fonts.cpp, shaping through SkShaper and HarfBuzz, and SkParagraph's layout, fallback, hit
// testing and drawing. See library/text.md.
#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "modules/skparagraph/include/FontCollection.h"
#include "modules/skparagraph/include/Paragraph.h"
#include "modules/skparagraph/include/ParagraphBuilder.h"
#include "modules/skshaper/include/SkShaper.h"
#include "modules/skshaper/include/SkShaper_harfbuzz.h"
#include "modules/skshaper/utils/FactoryHelpers.h"
#include "modules/skunicode/include/SkUnicode_icu.h"
#include <cstdio>
#include <skia/fonts.h>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

using namespace skia::textlayout;

// Adds up the advances of the runs SkShaper produces.
class Width : public SkShaper::RunHandler {
public:
  float width = 0;

  void beginLine() override {}
  void runInfo(const RunInfo &) override {}
  void commitRunInfo() override {}
  Buffer runBuffer(const RunInfo &info) override {
    glyphs_.resize(info.glyphCount);
    positions_.resize(info.glyphCount);
    return {glyphs_.data(), positions_.data(), nullptr, nullptr, {0, 0}};
  }
  void commitRunBuffer(const RunInfo &info) override { width += info.fAdvance.fX; }
  void commitLine() override {}

private:
  std::vector<SkGlyphID> glyphs_;
  std::vector<SkPoint> positions_;
};

// The width SkShaper gives `text` in `font`.
float shapedWidth(SkShaper &shaper, const SkFont &font, const char *text) {
  Width handler;
  shaper.shape(text, strlen(text), font, true, 1e6f, &handler);
  return handler.width;
}

std::unique_ptr<Paragraph> layOut(sk_sp<FontCollection> collection, sk_sp<SkUnicode> unicode,
                                  const std::u16string &text, float width) {
  ParagraphStyle paragraphStyle;
  TextStyle style;
  style.setFontFamilies({SkString("Noto Sans")});
  style.setFontSize(20);
  style.setColor(SK_ColorBLACK);
  paragraphStyle.setTextStyle(style);
  auto builder = ParagraphBuilder::make(paragraphStyle, collection, unicode);
  builder->pushStyle(style);
  builder->addText(text);
  auto paragraph = builder->Build();
  paragraph->layout(width);
  return paragraph;
}
} // namespace

int main() {
  auto manager = desktop::skia::makeFontManager({FONT_DIRECTORY, "/nonexistent"});

  // Families are named by the fonts themselves.
  auto sans = manager->matchFamilyStyle("Noto Sans", SkFontStyle::Normal());
  auto bold = manager->matchFamilyStyle("Noto Sans", SkFontStyle::Bold());
  auto mono = manager->matchFamilyStyle("JetBrainsMono Nerd Font Mono", SkFontStyle::Normal());
  check("Noto Sans is found by its family name", sans != nullptr);
  check("its bold style is bold", bold && bold->fontStyle().weight() == SkFontStyle::kBold_Weight);
  check("the monospace family is found by its typographic name", mono && mono->isFixedPitch());
  check("and by its legacy name",
        manager->matchFamilyStyle("JetBrainsMono NFM", SkFontStyle::Normal()) != nullptr);
  check("an absent family is not found", !manager->matchFamilyStyle("No Such Family", {}));

  // The same directory twice: the second adds nothing the first already had.
  auto twice = desktop::skia::makeFontManager({FONT_DIRECTORY, FONT_DIRECTORY});
  check("an earlier directory hides a later one's styles",
        twice->matchFamily("Noto Sans")->count() == manager->matchFamily("Noto Sans")->count());

  // Shaping with HarfBuzz: A is kerned against V.
  SkFont font(sans, 20);
  auto unicode = SkUnicodes::ICU::Make();
  check("ICU's SkUnicode is made", unicode != nullptr);
  auto shaper = SkShapers::HB::ShaperDrivenWrapper(unicode, manager);
  check("a HarfBuzz shaper is made", shaper != nullptr);
  if (shaper) {
    check("A is kerned against V",
          shapedWidth(*shaper, font, "AV") < shapedWidth(*shaper, font, "AH"));
    check("shaping measures", shapedWidth(*shaper, font, "AH") > 20);
  }

  // Paragraphs: wrapping, hit testing, fallback and drawing.
  auto collection = sk_make_sp<FontCollection>();
  collection->setDefaultFontManager(manager);
  auto line = layOut(collection, unicode, u"The quick brown fox", 1000);
  check("a short paragraph is one line", line->lineNumber() == 1);
  auto wrapped = layOut(collection, unicode, u"The quick brown fox jumps over the lazy dog", 120);
  check("a long paragraph wraps", wrapped->lineNumber() > 2);

  // A caret before the q of "quick", found from a point just right of its left edge.
  auto boxes = line->getRectsForRange(4, 5, RectHeightStyle::kTight, RectWidthStyle::kTight);
  check("a range has a box", boxes.size() == 1);
  if (boxes.size() == 1) {
    auto found = line->getGlyphPositionAtCoordinate(boxes[0].rect.left() + 1, 10);
    check("hit testing finds the character", found.position == 4);
  }

  // A powerline symbol is in the Nerd Font, not Noto Sans, so it falls back rather than going
  // unresolved.
  auto symbol = layOut(collection, unicode, u"ab", 1000);
  check("a missing glyph falls back to another installed font", symbol->unresolvedGlyphs() == 0);

  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(300, 40));
  surface->getCanvas()->clear(SK_ColorWHITE);
  line->paint(surface->getCanvas(), 0, 0);
  SkPixmap pixels;
  bool inked = false;
  if (surface->peekPixels(&pixels)) {
    for (int y = 0; y < 40 && !inked; ++y) {
      for (int x = 0; x < 300 && !inked; ++x) {
        inked = pixels.getColor(x, y) != SK_ColorWHITE;
      }
    }
  }
  check("painting a paragraph inks pixels", inked);

  if (failures) {
    std::fprintf(stderr, "%d text check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
