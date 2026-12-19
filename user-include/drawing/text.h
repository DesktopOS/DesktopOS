/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Text
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string_view>
#include <vector>

// One line of text in one font, shaped by HarfBuzz through Skia, with characters the font lacks
// drawn from other installed fonts. See library/drawing/README.md#text and library/text.md.
namespace desktop::drawing {

// The installed fonts: /User/Fonts, then /Desktop/Fonts, read the first time anything asks and kept
// for the process. On the build machine, the tree's fonts/ directory. Families are named as the
// fonts name themselves.
Export sk_sp<SkFontMgr> installedFonts();

// Where UTF-8 text divides, as byte offsets, from ICU through SkUnicode. Each list is sorted,
// begins with zero and ends with the text's length.
struct Breaks {
  // The start of each grapheme cluster, the character a person sees: e and a combining accent, a
  // flag, or a family of emoji joined by zero-width joiners is one.
  std::vector<size_t> graphemes;

  // Word boundaries (Unicode's UAX #29): a word, a run of white space and each punctuation mark
  // are segments of their own.
  std::vector<size_t> words;

  // Where a line may wrap (UAX #14), after the white space that ends a line.
  std::vector<size_t> lines;

  // Per byte, whether it is part of white space, so a caller can tell a word segment from a gap.
  std::vector<bool> space;
};
Export Breaks breaks(std::string_view text);

// Metrics in whole pixels. Ascent and descent are distances above and below the baseline, and
// lineHeight the baseline spacing, at least their sum. Advance is the advance of a zero, which is
// every character's in a monospaced font: a terminal cell's width.
struct Metrics {
  uint32_t ascent = 0;
  uint32_t descent = 0;
  uint32_t lineHeight = 0;
  uint32_t advance = 0;
};

// How a Text draws figures. Tabular asks the font for figures of one width (OpenType's tnum, where
// the font has it) and does not kern between neighboring figures, so numbers written alike line up
// in a column and a clock does not shift as it ticks. Only 0 to 9: the C library and the locale
// library write numbers in them whatever the locale.
enum class Figures : uint8_t { Default, Tabular };

class Export Text {
public:
  // `family` in bold or regular with an em of `pixels`, from installedFonts(). Null if the family
  // is not installed. A bold the family does not have is its nearest style. The em need not be a
  // whole number of pixels: window::emPixels gives a logical size's exactly.
  static std::unique_ptr<Text> open(std::string_view family, bool bold, float pixels,
                                    Figures figures = Figures::Default);

  // The same over a typeface already found.
  static std::unique_ptr<Text> open(sk_sp<SkTypeface> typeface, float pixels,
                                    Figures figures = Figures::Default);

  ~Text();
  Text(const Text &) = delete;
  Text &operator=(const Text &) = delete;

  // Draws `text` with its left end at `pen` and returns where it ends, rounded to a whole pixel.
  // Shaped as a whole, so kerning and ligatures apply and right-to-left runs are reordered. Its
  // glyphs fall between pixels as their advances add up; only the end is rounded.
  int32_t draw(SkCanvas &canvas, std::string_view text, int32_t pen, int32_t baseline,
               SkColor color);

  // Draws one character, unshaped, as a terminal cell does, and returns the pen after it.
  int32_t draw(SkCanvas &canvas, char32_t character, int32_t pen, int32_t baseline, SkColor color);

  // How far draw() would move the pen.
  int32_t measure(std::string_view text) const;

  // Whether the font itself has every character of `text`. Where it does not, the first draw or
  // measure looks in the other installed fonts and reads the one it finds, which can take longer
  // than a frame. False for text that asks for emoji presentation (U+FE0F).
  bool covers(std::string_view text) const;

  // How far the ink of `character` rises above the baseline, for centering by ink rather than by
  // the ascent, which leaves room for accents.
  int32_t inkTop(char32_t character) const;

  const Metrics &metrics() const;
  const SkFont &font() const;

private:
  struct State;
  explicit Text(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};
} // namespace desktop::drawing
