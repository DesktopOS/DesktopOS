/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Text
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkPaint.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkTypeface.h"
#include "modules/skshaper/include/SkShaper.h"
#include "modules/skshaper/include/SkShaper_harfbuzz.h"
#include "modules/skshaper/include/SkShaper_skunicode.h"
#include "modules/skunicode/include/SkUnicode_icu.h"
#include <algorithm>
#include <base/layers.h>
#include <cmath>
#include <drawing/text.h>
#include <skia/fonts.h>
#include <string>
#include <text/utf8.h>
#include <unordered_map>
#include <vector>
#ifdef ICU_DATA_DIRECTORY
#include <unicode/putil.h>
#endif

// Builds on the host as well as the target: the host build defines FONT_DIRECTORY, the tree's
// fonts, in place of the installed ones, and ICU_DATA_DIRECTORY, where the build keeps ICU's data.
namespace desktop::drawing {
namespace {

// Text measured or drawn this many times over is kept shaped; a larger set is dropped and shaped
// again, which costs time rather than memory without bound.
constexpr size_t kShapedLimit = 512;

int32_t whole(float value) { return static_cast<int32_t>(std::lround(value)); }

// Shapes into a blob positioned on a baseline at zero, and adds up the advance. One line: the
// width given the shaper is unbounded, so it never wraps.
class Builder : public SkShaper::RunHandler {
public:
  float advance = 0;

  sk_sp<SkTextBlob> blob() { return builder_.make(); }

  void beginLine() override {}
  void runInfo(const RunInfo &) override {}
  void commitRunInfo() override {}
  Buffer runBuffer(const RunInfo &info) override {
    const auto &run = builder_.allocRunPos(info.fFont, static_cast<int>(info.glyphCount));
    return {run.glyphs, run.points(), nullptr, nullptr, {advance, 0}};
  }
  void commitRunBuffer(const RunInfo &info) override { advance += info.fAdvance.fX; }
  void commitLine() override {}

private:
  SkTextBlobBuilder builder_;
};

// Shaping one line still asks ICU for line breaks, which need its data. An installed library finds
// that itself; the build machine's is told where the build keeps it.
sk_sp<SkUnicode> unicodeSupport() {
  static auto made = [] {
#ifdef ICU_DATA_DIRECTORY
    u_setDataDirectory(ICU_DATA_DIRECTORY);
#endif
    return SkUnicodes::ICU::Make();
  }();
  return made;
}

// Characters that select or join rather than draw: zero-width joiners and non-joiners and variation
// selectors. A font need not have them for a cluster to be its.
bool joining(char32_t character) {
  return character == 0x200c || character == 0x200d ||
         (character >= 0xfe00 && character <= 0xfe0f) ||
         (character >= 0xe0100 && character <= 0xe01ef);
}

// The font for each grapheme cluster, so that a cluster is shaped whole in one font: an emoji
// sequence joined by zero-width joiners reaches the emoji font's ligature for it, and a letter its
// marks. Skia's own iterator ends a run at any character the requested font has, and every text
// font has the joiner, which would split the sequence into its parts. A cluster asking for emoji
// presentation (U+FE0F) asks the font manager for a color font even when the requested font has a
// glyph for its character.
class ClusterFonts : public SkShaper::FontRunIterator {
public:
  ClusterFonts(std::string_view text, const SkFont &font, SkFontMgr &fonts);

  void consume() override { current_ = next_++; }
  size_t endOfCurrentRun() const override { return runs_[current_].end; }
  bool atEnd() const override { return next_ == runs_.size(); }
  const SkFont &currentFont() const override { return runs_[current_].font; }

private:
  struct Run {
    size_t end;
    SkFont font;
  };
  std::vector<Run> runs_;
  size_t current_ = 0;
  size_t next_ = 0;
};

// Every character boundary, for when ICU cannot say more.
std::vector<size_t> characters(std::string_view text) {
  std::vector<size_t> found = {0};
  for (size_t offset = 0; offset < text.size();) {
    desktop::text::next(text, offset);
    found.push_back(offset);
  }
  return found;
}

// Makes a boundary list complete: sorted, unique, from zero to `end`.
void close(std::vector<size_t> &list, size_t end) {
  list.push_back(0);
  list.push_back(end);
  std::sort(list.begin(), list.end());
  list.erase(std::unique(list.begin(), list.end()), list.end());
  while (!list.empty() && list.back() > end) {
    list.pop_back();
  }
}
} // namespace

ClusterFonts::ClusterFonts(std::string_view text, const SkFont &font, SkFontMgr &fonts) {
  auto style = font.getTypeface() ? font.getTypeface()->fontStyle() : SkFontStyle();
  const auto graphemes = breaks(text).graphemes;
  for (size_t index = 0; index + 1 < graphemes.size(); ++index) {
    auto cluster = text.substr(graphemes[index], graphemes[index + 1] - graphemes[index]);
    std::vector<char32_t> characters;
    bool emoji = false;
    for (size_t offset = 0; offset < cluster.size();) {
      auto character = desktop::text::next(cluster, offset);
      emoji = emoji || character == 0xfe0f;
      if (!joining(character)) {
        characters.push_back(character);
      }
    }
    auto covers = [&](const SkFont &candidate) {
      for (auto character : characters) {
        if (!candidate.unicharToGlyph(static_cast<SkUnichar>(character))) {
          return false;
        }
      }
      return true;
    };

    SkFont chosen = font;
    if (!characters.empty() && (emoji || !covers(font))) {
      const char *presentation = "und-Zsye";
      if (auto other = fonts.matchFamilyStyleCharacter(
              nullptr, style, emoji ? &presentation : nullptr, emoji ? 1 : 0,
              static_cast<SkUnichar>(characters[0]))) {
        SkFont candidate = font;
        candidate.setTypeface(std::move(other));
        if (covers(candidate) || !covers(font)) {
          chosen = candidate;
        }
      }
    }

    if (!runs_.empty() && runs_.back().font.getTypeface() == chosen.getTypeface()) {
      runs_.back().end = graphemes[index + 1];
    } else {
      runs_.push_back({graphemes[index + 1], chosen});
    }
  }
}

Breaks breaks(std::string_view text) {
  Breaks found;
  found.space.assign(text.size(), false);
  auto unicode = unicodeSupport();
  std::string copy(text);
  skia_private::TArray<SkUnicode::CodeUnitFlags, true> flags;
  if (unicode && !text.empty() &&
      unicode->computeCodeUnitFlags(copy.data(), static_cast<int>(copy.size()), false, &flags)) {
    for (int at = 0; at < flags.size() && static_cast<size_t>(at) <= text.size(); ++at) {
      if (flags[at] & SkUnicode::kGraphemeStart) {
        found.graphemes.push_back(static_cast<size_t>(at));
      }
      if (flags[at] & (SkUnicode::kSoftLineBreakBefore | SkUnicode::kHardLineBreakBefore)) {
        found.lines.push_back(static_cast<size_t>(at));
      }
      if (static_cast<size_t>(at) < text.size() &&
          (flags[at] & SkUnicode::kPartOfWhiteSpaceBreak)) {
        found.space[static_cast<size_t>(at)] = true;
      }
    }
    std::vector<SkUnicode::Position> words;
    if (unicode->getUtf8Words(copy.data(), static_cast<int>(copy.size()), nullptr, &words)) {
      found.words.assign(words.begin(), words.end());
    }
  } else {
    found.graphemes = characters(text);
  }
  if (found.words.empty()) {
    found.words = found.graphemes;
  }
  close(found.graphemes, text.size());
  close(found.words, text.size());
  close(found.lines, text.size());
  return found;
}

sk_sp<SkFontMgr> installedFonts() {
  static auto fonts = [] {
    std::vector<std::string> directories;
#ifdef FONT_DIRECTORY
    directories.emplace_back(FONT_DIRECTORY);
#else
    for (const auto &root : base::kLayers) {
      directories.emplace_back(std::string(root.path) + "/Fonts");
    }
#endif
    return skia::makeFontManager(directories);
  }();
  return fonts;
}

// The features a tabular Text shapes `text` with: tnum throughout, which a font without it ignores,
// and kerning off over each run of figures, so HarfBuzz kerns no pair with a figure in it. Kerning
// is what misaligns some fonts whose figures already share one width, such as Arimo's 1 against 1.
std::vector<SkShaper::Feature> tabularFeatures(std::string_view text) {
  std::vector<SkShaper::Feature> features = {
      {SkSetFourByteTag('t', 'n', 'u', 'm'), 1, 0, text.size()}};
  auto figure = [&](size_t at) { return text[at] >= '0' && text[at] <= '9'; };
  for (size_t start = 0; start < text.size();) {
    if (!figure(start)) {
      ++start;
      continue;
    }
    auto end = start + 1;
    while (end < text.size() && figure(end)) {
      ++end;
    }
    features.push_back({SkSetFourByteTag('k', 'e', 'r', 'n'), 0, start, end});
    start = end;
  }
  return features;
}

struct Text::State {
  SkFont font;
  Metrics metrics;
  Figures figures = Figures::Default;
  std::unique_ptr<SkShaper> shaper;

  struct Shaped {
    sk_sp<SkTextBlob> blob;
    int32_t advance = 0;
  };
  std::unordered_map<std::string, Shaped> shaped;

  // A character drawn alone, in the font that has it, or as this font's missing-glyph box (glyph
  // zero) when no installed font does, so it takes a visible column rather than vanishing.
  struct Glyph {
    SkFont font;
    SkGlyphID id = 0;
    int32_t advance = 0;
  };
  std::unordered_map<char32_t, Glyph> glyphs;

  const Shaped &shape(std::string_view text) {
    auto found = shaped.find(std::string(text));
    if (found != shaped.end()) {
      return found->second;
    }
    if (shaped.size() >= kShapedLimit) {
      shaped.clear();
    }
    Builder builder;
    if (shaper && !text.empty()) {
      // A left-to-right paragraph, which reorders right-to-left runs within it.
      ClusterFonts fonts(text, font, *installedFonts());
      auto bidi =
          SkShapers::unicode::BidiRunIterator(unicodeSupport(), text.data(), text.size(), 0);
      auto script = SkShapers::HB::ScriptRunIterator(text.data(), text.size());
      auto language = SkShaper::MakeStdLanguageRunIterator(text.data(), text.size());
      auto features =
          figures == Figures::Tabular ? tabularFeatures(text) : std::vector<SkShaper::Feature>();
      if (bidi && script && language) {
        shaper->shape(text.data(), text.size(), fonts, *bidi, *script, *language, features.data(),
                      features.size(), 1e9f, &builder);
      }
    }
    Shaped made{builder.blob(), whole(builder.advance)};
    return shaped.emplace(std::string(text), std::move(made)).first->second;
  }

  const Glyph &glyph(char32_t character) {
    auto found = glyphs.find(character);
    if (found != glyphs.end()) {
      return found->second;
    }
    Glyph made{font, font.unicharToGlyph(static_cast<SkUnichar>(character)), 0};
    if (!made.id) {
      auto typeface = font.getTypeface();
      if (auto other = installedFonts()->matchFamilyStyleCharacter(
              nullptr, typeface ? typeface->fontStyle() : SkFontStyle(), nullptr, 0,
              static_cast<SkUnichar>(character))) {
        made.font.setTypeface(other);
        made.id = made.font.unicharToGlyph(static_cast<SkUnichar>(character));
      }
    }
    made.advance = whole(made.font.getWidth(made.id));
    return glyphs.emplace(character, made).first->second;
  }
};

Text::Text(std::unique_ptr<State> state) : state_(std::move(state)) {}
Text::~Text() = default;

std::unique_ptr<Text> Text::open(std::string_view family, bool bold, float pixels,
                                 Figures figures) {
  auto typeface = installedFonts()->matchFamilyStyle(
      std::string(family).c_str(), bold ? SkFontStyle::Bold() : SkFontStyle::Normal());
  return typeface ? open(std::move(typeface), pixels, figures) : nullptr;
}

std::unique_ptr<Text> Text::open(sk_sp<SkTypeface> typeface, float pixels, Figures figures) {
  if (!typeface || !(pixels > 0)) {
    return nullptr;
  }
  auto state = std::make_unique<State>();
  state->figures = figures;

  // Grayscale antialiasing, hinted only vertically, so the baseline, x-height and cap height fall
  // on whole pixels, with the font's own advances and glyphs placed between pixels, so text is as
  // wide as its size says at every size and scale. Advances rounded to whole pixels would make Noto
  // Sans's lines up to about 6% wider at some sizes than others, and space letters unevenly.
  state->font = SkFont(std::move(typeface), static_cast<SkScalar>(pixels));
  state->font.setEdging(SkFont::Edging::kAntiAlias);
  state->font.setHinting(SkFontHinting::kSlight);
  state->font.setSubpixel(true);
  state->font.setLinearMetrics(true);

  SkFontMetrics measured;
  state->font.getMetrics(&measured);
  auto &metrics = state->metrics;
  metrics.ascent = static_cast<uint32_t>(std::max(0, whole(-measured.fAscent)));
  metrics.descent = static_cast<uint32_t>(std::max(0, whole(measured.fDescent)));

  // At least ascent plus descent: each is rounded separately, and spacing lines by less than their
  // ink would clip descenders against the next line.
  auto line = whole(-measured.fAscent + measured.fDescent + measured.fLeading);
  metrics.lineHeight =
      std::max(static_cast<uint32_t>(std::max(0, line)), metrics.ascent + metrics.descent);
  metrics.advance = static_cast<uint32_t>(
      std::max(0, whole(state->font.measureText("0", 1, SkTextEncoding::kUTF8))));

  state->shaper = SkShapers::HB::ShaperDrivenWrapper(unicodeSupport(), installedFonts());
  return std::unique_ptr<Text>(new Text(std::move(state)));
}

int32_t Text::draw(SkCanvas &canvas, std::string_view text, int32_t pen, int32_t baseline,
                   SkColor color) {
  const auto &shaped = state_->shape(text);
  if (shaped.blob) {
    SkPaint paint;
    paint.setColor(color);
    canvas.drawTextBlob(shaped.blob, static_cast<SkScalar>(pen), static_cast<SkScalar>(baseline),
                        paint);
  }
  return pen + shaped.advance;
}

int32_t Text::draw(SkCanvas &canvas, char32_t character, int32_t pen, int32_t baseline,
                   SkColor color) {
  const auto &glyph = state_->glyph(character);
  {
    SkPaint paint;
    paint.setColor(color);
    SkPoint at{0, 0};
    canvas.drawGlyphs({&glyph.id, 1}, {&at, 1},
                      {static_cast<SkScalar>(pen), static_cast<SkScalar>(baseline)}, glyph.font,
                      paint);
  }
  return pen + glyph.advance;
}

int32_t Text::measure(std::string_view text) const { return state_->shape(text).advance; }

bool Text::covers(std::string_view text) const {
  for (size_t offset = 0; offset < text.size();) {
    auto character = desktop::text::next(text, offset);
    if (character == 0xfe0f ||
        (!joining(character) && !state_->font.unicharToGlyph(static_cast<SkUnichar>(character)))) {
      return false;
    }
  }
  return true;
}

int32_t Text::inkTop(char32_t character) const {
  const auto &glyph = state_->glyph(character);
  return whole(-glyph.font.getBounds(glyph.id, nullptr).top());
}

const Metrics &Text::metrics() const { return state_->metrics; }
const SkFont &Text::font() const { return state_->font; }
} // namespace desktop::drawing
