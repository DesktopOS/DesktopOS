/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// UTF-8 and file name matching on the build machine: user-include/text/utf8.h, the generated
// user-include/text/casefold.h, and user-include/filesystem/name.h over them. Every folding is
// checked against the character database by tools/unicode_tables_test.py; this checks the C++ that
// reads the table and the comparisons built on it.
#include <cstdio>
#include <filesystem/name.h>
#include <string>
#include <text/casefold.h>
#include <text/utf8.h>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

void decoding() {
  using desktop::text::count;
  using desktop::text::kReplacement;
  using desktop::text::next;

  std::string_view text = "A\xc3\xa9\xe2\x80\xa6\xf0\x9f\x99\x82";
  size_t offset = 0;
  check("ASCII is one byte", next(text, offset) == U'A' && offset == 1);
  check("two bytes are a Latin-1 letter", next(text, offset) == 0xe9 && offset == 3);
  check("three bytes are an ellipsis", next(text, offset) == 0x2026 && offset == 6);
  check("four bytes reach past the basic plane", next(text, offset) == 0x1f642 && offset == 10);
  check("four characters were counted", count(text) == 4);

  std::string_view broken = "\xc3Z";
  offset = 0;
  char32_t malformed = 0;
  check("a truncated sequence is replaced",
        next(broken, offset, &malformed) == kReplacement && offset == 1);
  check("and reported with its byte", malformed == desktop::text::kFirstMalformed + 0xc3);
  check("and does not swallow what follows", next(broken, offset) == U'Z');

  std::string_view overlong = "\xc0\xaf";
  offset = 0;
  check("an overlong sequence is replaced", next(overlong, offset) == kReplacement);
  std::string_view surrogate = "\xed\xa0\x80";
  offset = 0;
  check("a surrogate is replaced", next(surrogate, offset) == kReplacement);
  std::string_view stray = "\x80";
  offset = 0;
  check("a stray continuation is replaced", next(stray, offset) == kReplacement && offset == 1);

  std::string_view replacement = "\xef\xbf\xbd";
  offset = 0;
  malformed = 0;
  next(replacement, offset, &malformed);
  check("an encoded U+FFFD is not malformed", malformed == 0);
}

void validating() {
  using desktop::text::valid;
  check("ASCII is valid", valid("plain.txt"));
  check("letters beyond ASCII are valid", valid("\xc3\xa9t\xc3\xa9"));
  check("emoji are valid", valid("\xf0\x9f\x99\x82"));
  check("an empty name is valid", valid(""));
  check("a byte of a legacy code page is not", !valid("caf\xe9"));
  check("a truncated sequence is not", !valid("\xe2\x80"));
  check("an encoded surrogate is not", !valid("\xed\xa0\x80"));
}

void appending() {
  std::string into;
  for (char32_t character : {U'A', char32_t{0xe9}, char32_t{0x2026}, char32_t{0x1f642}}) {
    desktop::text::append(into, character);
  }
  check("appending writes each length", into == "A\xc3\xa9\xe2\x80\xa6\xf0\x9f\x99\x82");

  into.clear();
  desktop::text::append(into, 0xd800);
  desktop::text::append(into, 0x110000);
  check("what UTF-8 cannot carry is replaced", into == "\xef\xbf\xbd\xef\xbf\xbd");
}

void folding() {
  using desktop::text::fold;
  check("ASCII capitals fold", fold(U'A') == U'a' && fold(U'Z') == U'z');
  check("everything else in ASCII stays", fold(U'a') == U'a' && fold(U'_') == U'_');
  check("Latin-1 capitals fold", fold(0xc9) == 0xe9 && fold(0xe9) == 0xe9);
  check("alternating pairs fold", fold(0x100) == 0x101 && fold(0x101) == 0x101);
  check("the Kelvin sign folds to k", fold(0x212a) == U'k');
  check("final sigma folds with sigma", fold(0x3a3) == 0x3c3 && fold(0x3c2) == 0x3c3);
  check("sharp s stays", fold(0xdf) == 0xdf);
  check("an ideograph stays", fold(0x4e00) == 0x4e00);
  check("the last character stays", fold(0x10ffff) == 0x10ffff);
}

void names() {
  using desktop::filesystem::compareNames;
  using desktop::filesystem::sameName;
  check("ASCII case is ignored", sameName("Read Me.TXT", "read me.txt"));
  check("other cases are ignored", sameName("\xc3\x89t\xc3\xa9", "\xc3\xa9T\xc3\x89"));
  check("folding may change byte length", sameName("\xe2\x84\xaa", "K"));
  check("but different names differ", !sameName("a", "b") && !sameName("ab", "a"));
  check("sharp s is not ss", !sameName("Stra\xc3\x9f"
                                       "e",
                                       "STRASSE"));
  check("names are not normalized", !sameName("\xc3\xa9", "e\xcc\x81"));
  check("malformed bytes match only themselves",
        sameName("\xff", "\xff") && !sameName("\xff", "\xfe") && !sameName("\xff", "\xef\xbf\xbd"));

  check("comparison orders by folded character",
        compareNames("apple", "Banana") < 0 && compareNames("Banana", "apple") > 0);
  check("a prefix sorts first", compareNames("ab", "abc") < 0 && compareNames("abc", "AB") > 0);
  check("equal names compare equal", compareNames("\xc3\x89", "\xc3\xa9") == 0);
}
} // namespace

int main() {
  decoding();
  validating();
  appending();
  folding();
  names();
  if (failures) {
    std::fprintf(stderr, "%d name check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
