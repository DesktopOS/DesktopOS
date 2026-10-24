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
// a name first. Every file is scanned once, here; a typeface maps its file when it is first used,
// so processes share the pages. A directory that does not exist is skipped. See
// ports/skia/README.md#text.
SK_API sk_sp<SkFontMgr> makeFontManager(const std::vector<std::string> &directories);
} // namespace desktop::skia
