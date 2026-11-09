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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <skia/fonts.h>
#include <string>
#include <unistd.h>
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

// The family of the typeface `manager` gives for `name`, or nothing.
std::string family(SkFontMgr &manager, const char *name, SkFontStyle style = {}) {
  SkString found;
  if (auto typeface = manager.matchFamilyStyle(name, style)) {
    typeface->getFamilyName(&found);
  }
  return found.c_str();
}

// The family fallback draws `character` with for a caller writing in `languages`, the last the
// most significant.
std::string fallback(SkFontMgr &manager, SkUnichar character,
                     std::vector<const char *> languages = {}) {
  SkString found;
  if (auto typeface = manager.matchFamilyStyleCharacter(
          "Noto Sans", {}, languages.data(), static_cast<int>(languages.size()), character)) {
    typeface->getFamilyName(&found);
  }
  return found.c_str();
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

  // Noto Sans has every weight, upright and italic.
  auto italic = manager->matchFamilyStyle("Noto Sans", SkFontStyle::Italic());
  auto semibold = manager->matchFamilyStyle(
      "Noto Sans", SkFontStyle(600, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));
  check("Noto Sans has an italic", italic && italic->isItalic());
  check("and weights between regular and bold", semibold && semibold->fontStyle().weight() == 600);

  // Names match whatever their case, and Families.txt's aliases give the fonts drawn to the
  // metrics of the families pages ask for.
  check("a family is found whatever its case", family(*manager, "noto sans") == "Noto Sans");
  check("Arial is Arimo", family(*manager, "Arial") == "Arimo");
  check("Times New Roman is Tinos, whatever its case",
        family(*manager, "times new roman") == "Tinos");
  check("Courier New is Cousine, in bold too",
        family(*manager, "Courier New", SkFontStyle::Bold()) == "Cousine");
  check("Calibri is Carlito", family(*manager, "Calibri") == "Carlito");
  check("Cambria is Caladea", family(*manager, "Cambria") == "Caladea");
  check("Georgia is Gelasio", family(*manager, "Georgia") == "Gelasio");
  check("Comic Sans MS is Comic Relief", family(*manager, "Comic Sans MS") == "Comic Relief");
  check("the generic serif family is installed", family(*manager, "serif") == "Tinos");

  // A Families.txt in an earlier directory decides a name before a later one's; an alias is the
  // first of its families that is installed.
  char directory[] = "/tmp/skia-text-test-XXXXXX";
  if (mkdtemp(directory)) {
    auto file = std::string(directory) + "/Families.txt";
    std::ofstream(file) << "# A person's own.\nalias Arial = Not Installed, Tinos\n";
    auto overridden = desktop::skia::makeFontManager({directory, FONT_DIRECTORY});
    check("an earlier directory's alias wins", family(*overridden, "Arial") == "Tinos");
    check("and leaves the later one's others", family(*overridden, "Courier New") == "Cousine");
    std::remove(file.c_str());
    rmdir(directory);
  }

  // An index stands in for the fonts: in a directory holding nothing else, it gives the same
  // families and styles, and the other names they go by.
  namespace fs = std::filesystem;
  std::vector<std::string> fontPaths;
  for (const auto &entry : fs::directory_iterator(FONT_DIRECTORY)) {
    auto extension = entry.path().extension();
    if (extension == ".ttf" || extension == ".otf" || extension == ".ttc") {
      fontPaths.push_back(entry.path().string());
    }
  }
  char indexed[] = "/tmp/skia-index-test-XXXXXX";
  if (mkdtemp(indexed)) {
    auto index = std::string(indexed) + "/Index.txt";
    check("the index is written", desktop::skia::writeFontIndex(fontPaths, index));
    auto unread = desktop::skia::makeFontManager({indexed});
    auto same = unread->countFamilies() == manager->countFamilies();
    for (int at = 0; same && at < manager->countFamilies(); ++at) {
      SkString scanned, read;
      manager->getFamilyName(at, &scanned);
      unread->getFamilyName(at, &read);
      auto scannedSet = manager->createStyleSet(at);
      auto readSet = unread->createStyleSet(at);
      same = scanned == read && scannedSet->count() == readSet->count();
      for (int style = 0; same && style < scannedSet->count(); ++style) {
        SkFontStyle left, right;
        scannedSet->getStyle(style, &left, nullptr);
        readSet->getStyle(style, &right, nullptr);
        same = left == right;
      }
    }
    check("an index gives the families and styles the fonts do", same);
    auto typographic = unread->matchFamily("JetBrainsMono Nerd Font Mono");
    check("and the other names they go by", typographic && typographic->count() > 0);

    // An index this cannot read is passed over for the fonts beside it.
    std::ofstream(index) << "not an index\n";
    fs::copy_file(fs::path(FONT_DIRECTORY) / "Cousine-Regular.ttf",
                  fs::path(indexed) / "Cousine-Regular.ttf");
    auto scannedInstead = desktop::skia::makeFontManager({indexed});
    check("a bad index is passed over", family(*scannedInstead, "Cousine") == "Cousine");
    fs::remove_all(indexed);
  }

  // Fallback tries the Noto fonts for each script before the rest, so Hebrew comes from Noto Sans
  // Hebrew, not from Arimo before it in file-name order.
  check("Hebrew falls back to its Noto font", fallback(*manager, 0x05d0) == "Noto Sans Hebrew");
  check("Arabic to its own", fallback(*manager, 0x0627) == "Noto Sans Arabic");
  check("Telugu to its own", fallback(*manager, 0x0C15) == "Noto Sans Telugu");
  check("Khmer to its own", fallback(*manager, 0x1780) == "Noto Sans Khmer");
  // U+262F, the yin yang, is in Noto Sans Symbols and not Symbols 2 or Math.
  check("Symbols fills what Symbols 2 lacks", fallback(*manager, 0x262F) == "Noto Sans Symbols");

  // U+76F4 is drawn differently in Japan, Korea, China, Taiwan and Hong Kong. The caller's
  // languages choose the face, the most significant first.
  check("Japanese text takes the Japanese face",
        fallback(*manager, 0x76f4, {"ja"}) == "Noto Sans CJK JP");
  check("Korean the Korean", fallback(*manager, 0x76f4, {"ko"}) == "Noto Sans CJK KR");
  check("Simplified Chinese its own",
        fallback(*manager, 0x76f4, {"zh-Hans"}) == "Noto Sans CJK SC");
  check("Taiwan's Chinese the traditional face",
        fallback(*manager, 0x76f4, {"zh-TW"}) == "Noto Sans CJK TC");
  check("Hong Kong's its own", fallback(*manager, 0x76f4, {"zh-HK"}) == "Noto Sans CJK HK");
  check("the last language is the most significant",
        fallback(*manager, 0x76f4, {"ja", "zh-Hant"}) == "Noto Sans CJK TC");
  check("ideographic punctuation follows the language too",
        fallback(*manager, 0x3001, {"zh-Hant"}) == "Noto Sans CJK TC");
  // A star is in the CJK collection too, but it is not written in Japanese script.
  check("a symbol in Japanese text keeps the fallback order",
        fallback(*manager, 0x2605, {"ja"}) == "Noto Sans Symbols 2");
  check("the same question gets the same answer",
        fallback(*manager, 0x76f4, {"ko"}) == "Noto Sans CJK KR");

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
