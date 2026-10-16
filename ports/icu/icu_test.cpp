/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// ICU's common library on the build machine, over the installed data: that the data opens, and the
// grapheme, word and line boundaries, bidirectional levels and normalization that text layout and
// editing use. See README.md.
#include <cstdio>
#include <unicode/ubidi.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/unorm2.h>
#include <unicode/ustring.h>
#include <vector>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

std::vector<UChar> utf16(const char *text) {
  UErrorCode status = U_ZERO_ERROR;
  int32_t length = 0;
  u_strFromUTF8(nullptr, 0, &length, text, -1, &status);
  std::vector<UChar> into(static_cast<size_t>(length) + 1);
  status = U_ZERO_ERROR;
  u_strFromUTF8(into.data(), length + 1, nullptr, text, -1, &status);
  into.resize(static_cast<size_t>(length));
  return into;
}

// The boundaries `kind` finds in `text`, after the start.
std::vector<int32_t> boundaries(UBreakIteratorType kind, const char *text, UErrorCode &status) {
  auto units = utf16(text);
  std::vector<int32_t> found;
  auto *iterator = ubrk_open(kind, "en", units.data(), static_cast<int32_t>(units.size()), &status);
  if (U_FAILURE(status)) {
    return found;
  }
  for (auto at = ubrk_next(iterator); at != UBRK_DONE; at = ubrk_next(iterator)) {
    found.push_back(at);
  }
  ubrk_close(iterator);
  return found;
}
} // namespace

int main() {
  UErrorCode status = U_ZERO_ERROR;

  // Characters: e acute decomposed, a family of three joined by zero-width joiners (one
  // grapheme of eight code points), and a flag of two regional indicators.
  auto graphemes =
      boundaries(UBRK_CHARACTER,
                 "e\xcc\x81"
                 "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7"
                 "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8",
                 status);
  check("the break data opened", U_SUCCESS(status));
  check("three graphemes", graphemes.size() == 3);

  status = U_ZERO_ERROR;
  auto words = boundaries(UBRK_WORD, "don't stop", status);
  check("word boundaries keep an apostrophe inside a word",
        U_SUCCESS(status) && words.size() == 3 && words[0] == 5);

  status = U_ZERO_ERROR;
  auto lines = boundaries(UBRK_LINE, "one two-three", status);
  check("lines may break after a space and a hyphen",
        U_SUCCESS(status) && lines.size() == 3 && lines[0] == 4 && lines[1] == 8);

  // Bidirectional levels: Hebrew in an English paragraph is level one.
  status = U_ZERO_ERROR;
  auto mixed = utf16("abc \xd7\x90\xd7\x91 def");
  auto *bidi = ubidi_open();
  ubidi_setPara(bidi, mixed.data(), static_cast<int32_t>(mixed.size()), UBIDI_DEFAULT_LTR, nullptr,
                &status);
  check("the paragraph is left to right", ubidi_getParaLevel(bidi) == 0);
  check("Hebrew is embedded right to left", ubidi_getLevelAt(bidi, 4) == 1);
  check("there are three runs", ubidi_countRuns(bidi, &status) == 3);
  ubidi_close(bidi);

  // Normalization: NFC composes e and a combining acute.
  status = U_ZERO_ERROR;
  const auto *nfc = unorm2_getNFCInstance(&status);
  auto decomposed = utf16("e\xcc\x81");
  UChar composed[4] = {};
  auto length = unorm2_normalize(nfc, decomposed.data(), static_cast<int32_t>(decomposed.size()),
                                 composed, 4, &status);
  check("NFC composes", U_SUCCESS(status) && length == 1 && composed[0] == 0xe9);

  // Properties come from code, not data: emoji presentation and the general category.
  check("emoji present as emoji", u_hasBinaryProperty(0x1f600, UCHAR_EMOJI_PRESENTATION));
  check("a combining acute is a nonspacing mark", u_charType(0x0301) == U_NON_SPACING_MARK);

  if (failures) {
    std::fprintf(stderr, "%d ICU check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
