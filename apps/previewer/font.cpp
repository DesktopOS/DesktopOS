/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Font specimens for a preview
 *   Desktop Applications
 **********************************************************/
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkTypeface.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <hb.h>
#include <memory>
#include <skia/fonts.h>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <vector>

#include "previewer.h"

// A font file is shown as a specimen of it, drawn here: the alphabet and a sentence at a run of
// sizes, or for a font without Latin letters, a sentence in a script it has, or else the first of
// its characters. See library/ui/files.md#fonts.
namespace desktop::ui::files::previewer {
namespace {

// The specimen's width, its margin and the room between its lines, in logical units, and the color
// it is drawn in, on white, as a page of the font would be.
constexpr float kWidth = 640;
constexpr float kMargin = 20;
constexpr float kGap = 6;
constexpr SkColor kInk = SkColorSetRGB(0x1f, 0x1f, 0x1f);

// The sizes the sentence is shown at, in logical units.
constexpr float kSizes[] = {12, 18, 24, 36, 48, 72};

constexpr const char *kPangram = "The quick brown fox jumps over the lazy dog";

// A sentence in each of the scripts a font without Latin letters may have, the first it has all
// the characters of being shown: pangrams where the script has a well-known one.
constexpr const char *kSamples[] = {
    "Ταχίστη αλώπηξ βαφής ψημένη γη, δρασκελίζει υπέρ νωθρού κυνός",
    "Съешь же ещё этих мягких французских булок, да выпей чаю",
    "דג סקרן שט בים מאוכזב ולפתע מצא חברה",
    "نص حكيم له سر قاطع وذو شأن عظيم مكتوب على ثوب أخضر",
    "ऋषियों को सताने वाले दुष्ट राक्षसों के राजा रावण का सर्वनाश करने वाले",
    "เป็นมนุษย์สุดประเสริฐเลิศคุณค่า",
    "いろはにほへと ちりぬるを わかよたれそ つねならむ",
    "天地玄黄 宇宙洪荒 日月盈昃 辰宿列张",
    "다람쥐 헌 쳇바퀴에 타고파",
};

// The most characters shown for a font with none of the samples, as many to a row, and the size
// they are drawn at.
constexpr size_t kCharacters = 64;
constexpr size_t kCharactersAcross = 8;
constexpr float kCharacterSize = 36;

std::u32string charactersOf(std::string_view utf8) {
  std::u32string characters;
  for (size_t offset = 0; offset < utf8.size();) {
    characters.push_back(text::next(utf8, offset));
  }
  return characters;
}

// Whether `font` has a glyph for every character of `utf8` but its spaces.
bool covers(const SkFont &font, std::string_view utf8) {
  std::vector<SkUnichar> characters;
  for (auto character : charactersOf(utf8)) {
    if (character != U' ') {
      characters.push_back(static_cast<SkUnichar>(character));
    }
  }
  std::vector<SkGlyphID> glyphs(characters.size());
  font.unicharsToGlyphs(characters, glyphs);
  return std::none_of(glyphs.begin(), glyphs.end(), [](SkGlyphID glyph) { return glyph == 0; });
}

// The first kCharacters characters the font has a glyph for, other than controls and spaces, and
// their glyphs.
std::vector<SkGlyphID> firstGlyphs(const SkFont &font) {
  std::vector<SkGlyphID> found;
  constexpr SkUnichar kChunk = 4096;
  std::vector<SkUnichar> characters(kChunk);
  std::vector<SkGlyphID> glyphs(kChunk);
  for (SkUnichar start = 0; start < 0x30000 && found.size() < kCharacters; start += kChunk) {
    for (SkUnichar at = 0; at < kChunk; ++at) {
      characters[static_cast<size_t>(at)] = start + at;
    }
    font.unicharsToGlyphs(characters, glyphs);
    for (SkUnichar at = 0; at < kChunk && found.size() < kCharacters; ++at) {
      auto character = start + at;
      auto glyph = glyphs[static_cast<size_t>(at)];
      auto shown = character > 0x20 && (character < 0x7f || character > 0xa0) &&
                   (character < 0xd800 || character > 0xdfff);
      if (shown && glyph != 0 && std::find(found.begin(), found.end(), glyph) == found.end()) {
        found.push_back(glyph);
      }
    }
  }
  return found;
}

// A line of the specimen: text shaped by HarfBuzz at a size, or glyphs in a row.
struct Line {
  std::string text;
  std::vector<SkGlyphID> glyphs;
  float size = 0;
};

// The font's text shaped with HarfBuzz, which picks the script and direction from the text, as a
// blob starting at the origin, its glyphs placed as the font says.
class Shaper {
public:
  explicit Shaper(const SkData &contents) {
    auto *blob = hb_blob_create(static_cast<const char *>(contents.data()),
                                static_cast<unsigned>(contents.size()), HB_MEMORY_MODE_READONLY,
                                nullptr, nullptr);
    face_ = hb_face_create(blob, 0);
    hb_blob_destroy(blob);
    font_ = hb_font_create(face_);
    units_ = std::max(1u, hb_face_get_upem(face_));
  }
  ~Shaper() {
    hb_font_destroy(font_);
    hb_face_destroy(face_);
  }
  Shaper(const Shaper &) = delete;
  Shaper &operator=(const Shaper &) = delete;

  sk_sp<SkTextBlob> shape(const SkFont &font, std::string_view text) {
    auto *buffer = hb_buffer_create();
    hb_buffer_add_utf8(buffer, text.data(), static_cast<int>(text.size()), 0,
                       static_cast<int>(text.size()));
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(font_, buffer, nullptr, 0);
    unsigned count = 0;
    auto *infos = hb_buffer_get_glyph_infos(buffer, &count);
    auto *positions = hb_buffer_get_glyph_positions(buffer, &count);
    SkTextBlobBuilder builder;
    auto run = builder.allocRunPos(font, static_cast<int>(count));
    auto scale = font.getSize() / static_cast<float>(units_);
    float x = 0, y = 0;
    for (unsigned at = 0; at < count; ++at) {
      run.glyphs[at] = static_cast<SkGlyphID>(infos[at].codepoint);
      run.points()[at] = {x + static_cast<float>(positions[at].x_offset) * scale,
                          y - static_cast<float>(positions[at].y_offset) * scale};
      x += static_cast<float>(positions[at].x_advance) * scale;
      y -= static_cast<float>(positions[at].y_advance) * scale;
    }
    hb_buffer_destroy(buffer);
    return builder.make();
  }

private:
  hb_face_t *face_ = nullptr;
  hb_font_t *font_ = nullptr;
  unsigned units_ = 1;
};

// What the specimen shows of the font.
std::vector<Line> linesFor(const SkFont &font) {
  std::vector<Line> lines;
  if (covers(font, kPangram)) {
    for (const char *alphabet :
         {"ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz", "0123456789 .,:;!?&@"}) {
      if (covers(font, alphabet)) {
        lines.push_back({alphabet, {}, 24});
      }
    }
    for (auto size : kSizes) {
      lines.push_back({kPangram, {}, size});
    }
    return lines;
  }
  for (const char *sample : kSamples) {
    if (covers(font, sample)) {
      for (auto size : kSizes) {
        lines.push_back({sample, {}, size});
      }
      return lines;
    }
  }
  auto glyphs = firstGlyphs(font);
  for (size_t at = 0; at < glyphs.size(); at += kCharactersAcross) {
    auto end = std::min(glyphs.size(), at + kCharactersAcross);
    lines.push_back({{},
                     {glyphs.begin() + static_cast<ptrdiff_t>(at),
                      glyphs.begin() + static_cast<ptrdiff_t>(end)},
                     kCharacterSize});
  }
  return lines;
}

std::string styleOf(const SkFontStyle &style) {
  struct Named {
    int weight;
    const char *name;
  };
  constexpr Named kWeights[] = {{100, "Thin"},    {200, "Extra Light"}, {300, "Light"},
                                {400, "Regular"}, {500, "Medium"},      {600, "Semibold"},
                                {700, "Bold"},    {800, "Extra Bold"},  {900, "Black"}};
  const char *weight = "Regular";
  int nearest = 1000;
  for (auto named : kWeights) {
    if (std::abs(named.weight - style.weight()) < nearest) {
      nearest = std::abs(named.weight - style.weight());
      weight = named.name;
    }
  }
  if (style.slant() == SkFontStyle::kUpright_Slant) {
    return weight;
  }
  return std::strcmp(weight, "Regular") == 0 ? std::string("Italic")
                                             : std::string(weight) + " Italic";
}
} // namespace

bool isFont(const SkData &contents) {
  if (contents.size() < 4) {
    return false;
  }
  std::string_view tag(static_cast<const char *>(contents.data()), 4);
  return tag == std::string_view("\0\1\0\0", 4) || tag == "true" || tag == "OTTO" || tag == "ttcf";
}

::PreviewStatus showFont(sk_sp<SkData> contents, const Asked &asked,
                         ::Preview::OpenResults::Builder answer, Pages &pages) {
  std::string_view tag(static_cast<const char *>(contents->data()), 4);
  auto typeface = desktop::skia::makeFontManager({})->makeFromData(contents, 0);
  if (!typeface) {
    return ::PreviewStatus::UNKNOWN;
  }
  answer.setKind(::PreviewKind::FONT);
  answer.setFormat(tag == "ttcf"   ? "font collection"
                   : tag == "OTTO" ? "OpenType font"
                                   : "TrueType font");
  SkString family;
  typeface->getFamilyName(&family);
  auto title = std::string(family.c_str()) + " " + styleOf(typeface->fontStyle());
  answer.setTitle(title.substr(0, 200));

  // Laid out in logical units, and drawn at the scale asked for, or smaller to fit.
  SkFont measuring(typeface, 12);
  auto lines = linesFor(measuring);
  float height = kMargin;
  std::vector<float> baselines;
  for (const auto &line : lines) {
    SkFontMetrics metrics;
    SkFont(typeface, line.size).getMetrics(&metrics);
    baselines.push_back(height - metrics.fAscent);
    height += metrics.fDescent - metrics.fAscent + kGap;
  }
  height += kMargin - kGap;
  auto scale = std::min({asked.scale, static_cast<float>(asked.width) / kWidth,
                         static_cast<float>(asked.height) / height});
  auto across = std::max(1, static_cast<int>(std::lround(kWidth * scale)));
  auto down = std::max(1, static_cast<int>(std::lround(height * scale)));
  answer.setWidth(static_cast<uint32_t>(across));
  answer.setHeight(static_cast<uint32_t>(down));

  auto given = SkImageInfo::MakeN32Premul(across, down, SkColorSpace::MakeSRGB());
  if (!pages.make(given.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  auto surface =
      SkSurfaces::WrapPixels(given, reinterpret_cast<void *>(pages.address), given.minRowBytes());
  if (!surface) {
    return ::PreviewStatus::FAILED;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorWHITE);
  canvas->scale(scale, scale);
  canvas->clipRect(SkRect::MakeLTRB(kMargin, 0, kWidth - kMargin, height));
  SkPaint ink;
  ink.setColor(kInk);
  ink.setAntiAlias(true);
  Shaper shaper(*contents);
  for (size_t at = 0; at < lines.size(); ++at) {
    SkFont font(typeface, lines[at].size);
    font.setEdging(SkFont::Edging::kAntiAlias);
    font.setSubpixel(true);
    if (!lines[at].glyphs.empty()) {
      // Characters, each in a cell of its own.
      auto cell = (kWidth - 2 * kMargin) / static_cast<float>(kCharactersAcross);
      for (size_t index = 0; index < lines[at].glyphs.size(); ++index) {
        auto glyph = lines[at].glyphs[index];
        canvas->drawSimpleText(&glyph, sizeof(glyph), SkTextEncoding::kGlyphID,
                               kMargin + cell * static_cast<float>(index), baselines[at], font,
                               ink);
      }
      continue;
    }
    if (auto blob = shaper.shape(font, lines[at].text)) {
      canvas->drawTextBlob(blob, kMargin, baselines[at], ink);
    }
  }
  setPixels(answer.initPixels(), given);
  return ::PreviewStatus::DECODED;
}
} // namespace desktop::ui::files::previewer
