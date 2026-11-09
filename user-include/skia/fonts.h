/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed fonts for Skia
 *   Desktop Skia Port
 **********************************************************/
#pragma once

#include "include/core/SkFontMgr.h"
#include "include/core/SkRefCnt.h"
#include <string>
#include <vector>

namespace desktop::skia {
// A font manager over the font files in `directories`, read with Skia's FreeType typeface. Families
// and styles come from the fonts themselves, and aliases, fallback order and languages from each
// directory's Families.txt. A family and style found in an earlier directory hides the same in a
// later one, so a user's copy of a font replaces the system's, and an earlier Families.txt decides
// a name first. A directory with an index (writeFontIndex) has it read in place of its fonts, and
// any other has every file scanned once, here; either way a typeface opens and maps its file when
// it is first used, so processes share the pages. A directory that does not exist is skipped. See
// ports/skia/README.md#text.
SK_API sk_sp<SkFontMgr> makeFontManager(const std::vector<std::string> &directories);

// Writes to `output`, which should be Index.txt in the directory the files are installed in, what
// makeFontManager would learn by scanning the font files at `paths`. Fails if one is not a font.
// The manager trusts an index: its directory should not change after the index is written.
SK_API bool writeFontIndex(const std::vector<std::string> &paths, const std::string &output);
} // namespace desktop::skia
