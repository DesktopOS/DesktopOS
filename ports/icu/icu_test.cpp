/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// ICU on the build machine, over the installed data: that the data opens; the grapheme, word and
// line boundaries, bidirectional levels and normalization that text layout and editing use; and the
// collation and date, time and number formatting library/locale uses, in more than one locale. See
// README.md.
#include <cstdio>
#include <string>
#include <unicode/ubidi.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ucol.h>
#include <unicode/udat.h>
#include <unicode/udatpg.h>
#include <unicode/unorm2.h>
#include <unicode/unum.h>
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

std::string utf8(const UChar *text, int32_t length) {
  UErrorCode status = U_ZERO_ERROR;
  char into[256] = "";
  u_strToUTF8(into, sizeof(into), nullptr, text, length, &status);
  return U_SUCCESS(status) ? into : "";
}

// 21 October 2026, 15:04:05 UTC, by a pattern made from `skeleton` for `locale`.
std::string formatted(const char *locale, const char *skeleton) {
  UErrorCode status = U_ZERO_ERROR;
  auto *generator = udatpg_open(locale, &status);
  auto wanted = utf16(skeleton);
  UChar pattern[64];
  auto length = udatpg_getBestPattern(generator, wanted.data(), static_cast<int32_t>(wanted.size()),
                                      pattern, 64, &status);
  udatpg_close(generator);
  const UChar utc[] = {'U', 'T', 'C', 0};
  auto *format = udat_open(UDAT_PATTERN, UDAT_PATTERN, locale, utc, -1, pattern, length, &status);
  UChar text[128];
  auto written = udat_format(format, 1792595045000.0, text, 128, nullptr, &status);
  udat_close(format);
  return U_SUCCESS(status) ? utf8(text, written) : "(failed)";
}

std::string number(const char *locale, double value) {
  UErrorCode status = U_ZERO_ERROR;
  auto *format = unum_open(UNUM_DECIMAL, nullptr, 0, locale, nullptr, &status);
  UChar text[64];
  auto written = unum_formatDouble(format, value, text, 64, nullptr, &status);
  unum_close(format);
  return U_SUCCESS(status) ? utf8(text, written) : "(failed)";
}

// Whether `locale`'s collator puts `first` before `second`.
bool before(const char *locale, const char *first, const char *second, bool numeric = false) {
  UErrorCode status = U_ZERO_ERROR;
  auto *collator = ucol_open(locale, &status);
  if (numeric) {
    ucol_setAttribute(collator, UCOL_NUMERIC_COLLATION, UCOL_ON, &status);
  }
  auto result = ucol_strcollUTF8(collator, first, -1, second, -1, &status);
  ucol_close(collator);
  return U_SUCCESS(status) && result == UCOL_LESS;
}

void expectText(const char *name, const std::string &got, const char *wanted) {
  if (got != wanted) {
    std::fprintf(stderr, "%s: \"%s\", not \"%s\"\n", name, got.c_str(), wanted);
  }
  check(name, got == wanted);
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

  // Each locale's own patterns and names, and the hour cycle a keyword chooses over the locale's.
  expectText("an American time", formatted("en_US", "jm"), "3:04\u202fPM");
  expectText("a German time", formatted("de_DE", "jm"), "15:04");
  expectText("a 24-hour American time", formatted("en_US@hours=h23", "jm"), "15:04");
  expectText("a 12-hour German time", formatted("de_DE@hours=h12", "jm"), "3:04\u202fPM");
  expectText("a British date", formatted("en_GB", "yMd"), "21/10/2026");
  expectText("a French date", formatted("fr_FR", "yMMMMEEEEd"), "mercredi 21 octobre 2026");
  expectText("a Japanese date", formatted("ja_JP", "yMMMd"), "2026年10月21日");

  expectText("an American number", number("en_US", 1234567.5), "1,234,567.5");
  expectText("a German number", number("de_DE", 1234567.5), "1.234.567,5");
  expectText("a Swiss number", number("de_CH", 1234567.5), "1'234'567.5");
  expectText("an Indian number", number("en_IN", 1234567.5), "12,34,567.5");

  check("root collation puts a with a ring next to a", before("en_US", "\u00e5r", "b"));
  check("Swedish puts a with a ring after z", before("sv_SE", "z", "\u00e5r"));
  check("case is a tertiary difference", before("en_US", "apple", "Banana"));
  check("numeric collation orders numbers by value", before("en_US", "file2", "file10", true));
  check("plain collation orders numbers by digit", before("en_US", "file10", "file2"));

  if (failures) {
    std::fprintf(stderr, "%d ICU check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
