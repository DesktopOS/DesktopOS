/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The bitmap glyphs, on their way out
 *   Desktop Font Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// What text was before <font/font.h>: ninety-five glyphs of Terminus at three fixed sizes, one bit
// per pixel, generated into tables by tools/mkfont.py and compiled into whoever draws.
//
// Here rather than in font.h because it is being retired, and a thing on its way out should be one
// file to delete rather than a section of a header to unpick. The Compositor's caption goes first
// and the Console's cells after it; when neither includes this, this and tools/mkfont.py and the
// terminus-font submodule all go together.
namespace desktop::font {

// The printable range, which is what these tables hold. Everything outside it is drawn as the
// space this begins with rather than as nothing, so that a byte nobody expected takes a column and
// is visible as a gap instead of vanishing.
inline constexpr char kFontFirst = 0x20;
inline constexpr char kFontLast = 0x7e;
inline constexpr uint32_t kFontGlyphs = kFontLast - kFontFirst + 1;

// Terminus Bold at one size, one uint16_t to a row with the high bit leftmost whatever the width --
// so the renderer walks a row the same way for every one of them. The tables are generated from
// external/terminus-font by tools/mkfont.py. Copyright (C) 2020 Dimitar Toshkov Zhekov; licensed
// under the SIL Open Font License 1.1 in external/terminus-font/OFL.TXT.
struct Font {
  uint32_t width;
  uint32_t height;
  const uint16_t *rows;

  const uint16_t *glyph(char character) const {
    auto index = (character >= kFontFirst && character <= kFontLast)
                     ? static_cast<uint32_t>(character - kFontFirst)
                     : 0u;
    return rows + static_cast<size_t>(index) * height;
  }
};

// Three sizes, because a glyph is a physical size rather than a number of pixels: how many pixels
// it takes is how dense the screen is. These are 1.0, 1.5 and 2.0, which is what makes a fractional
// scale something this system does rather than something its protocol merely allows.
extern const Font kFontAtOne;
extern const Font kFontAtOneAndAHalf;
extern const Font kFontAtTwo;

// A glyph is 8 by 16 at a scale of 1.0, which is what the three sizes above are multiples of. The
// console's cell is one of these, and so is the height a window's caption is built around.
inline constexpr uint32_t kCellHeightAtOne = 16;

// The one closest to the size a scale asks for. Nearest rather than exact, because a screen is
// whatever density it is and a scale nobody shipped a font for still has to be drawn at -- a
// slightly wrong size being better than a picture at the wrong size altogether.
inline const Font &fontFor(uint32_t scale) {
  const Font *fonts[] = {&kFontAtOne, &kFontAtOneAndAHalf, &kFontAtTwo};
  auto wanted = (kCellHeightAtOne * scale + 60) / 120;

  const Font *nearest = fonts[0];
  auto distance = wanted > nearest->height ? wanted - nearest->height : nearest->height - wanted;

  for (const auto *font : fonts) {
    auto apart = wanted > font->height ? wanted - font->height : font->height - wanted;
    if (apart < distance) {
      distance = apart;
      nearest = font;
    }
  }

  return *nearest;
}
} // namespace desktop::font
