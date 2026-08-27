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

// Terminus Bold at 16 by 32 pixels, one uint16_t to a row, the high bit leftmost. The table is
// generated from external/terminus-font/ter-u32b.bdf. Copyright (C) 2020 Dimitar Toshkov Zhekov;
// licensed under the SIL Open Font License 1.1 in external/terminus-font/OFL.TXT.
inline constexpr uint32_t kFontWidth = 16;
inline constexpr uint32_t kFontHeight = 32;

// The printable range, which is what a console draws. Everything outside it is drawn as the space
// this begins with rather than as nothing, so that a byte nobody expected takes a column and is
// visible as a gap instead of vanishing.
inline constexpr char kFontFirst = 0x20;
inline constexpr char kFontLast = 0x7e;
inline constexpr uint32_t kFontGlyphs = kFontLast - kFontFirst + 1;

extern const uint16_t kFont[kFontGlyphs][kFontHeight];
} // namespace desktop::console
