/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console glyphs
 *   Desktop Console
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::console {

// Eight by eight, one byte to a row, the high bit leftmost. The art the table is generated from is
// in tools/mkfont.py, which is where a glyph gets corrected: written as pixels rather than as hex
// so that a wrong one is visible in a diff.
//
// Original, so that a console owes nothing to anybody's font licence.
inline constexpr uint32_t kFontWidth = 8;
inline constexpr uint32_t kFontHeight = 8;

// The printable range, which is what a console draws. Everything outside it is drawn as the space
// this begins with rather than as nothing, so that a byte nobody expected takes a column and is
// visible as a gap instead of vanishing.
inline constexpr char kFontFirst = 0x20;
inline constexpr char kFontLast = 0x7e;
inline constexpr uint32_t kFontGlyphs = kFontLast - kFontFirst + 1;

extern const uint8_t kFont[kFontGlyphs][kFontHeight];
} // namespace desktop::console
