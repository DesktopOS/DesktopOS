/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// wcwidth() and wcswidth() are X/Open extensions, which the C library declares only when asked, as
// glibc does.
#define _XOPEN_SOURCE 700

#include "include/core/SkSurface.h"
#include <base/log.h>
#include <cerrno>
#include <climits>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <dirent.h>
#include <drawing/text.h>
#include <fcntl.h>
#include <fstream>
#include <hb.h>
#include <langinfo.h>
#include <locale>
#include <regex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unicode/putil.h>
#include <unicode/ubrk.h>
#include <unicode/ucol.h>
#include <unicode/unum.h>
#include <unicode/ustring.h>
#include <unistd.h>
#include <vector>

// The C library in UTF-8: the C locale's codeset, decoding and encoding, wide classes and case
// mappings over Unicode, wcwidth(), which locale names setlocale() accepts, and libc++'s wide
// strings, streams and facets over them. The tables come
// from tools/unicode-tables.py, whose own tests check them character by character on the build
// machine; this checks they reached the library. And file names in UTF-8 on each kind of volume:
// ill-formed names refused with EILSEQ, and others matched ignoring case beyond ASCII. See
// library/text.md.
namespace desktop::unicode_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Unicode check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

// What mbrtowc() makes of `bytes`: the character, and the count or error it returned.
struct Decoded {
  wchar_t character = 0;
  size_t result = 0;
};
Decoded decode(const char *bytes, size_t length) {
  mbstate_t state{};
  Decoded decoded;
  decoded.result = mbrtowc(&decoded.character, bytes, length, &state);
  return decoded;
}

void codeset(Checks &checks) {
  // Before any setlocale(), in the C locale every program starts in.
  checks.check(!strcmp(nl_langinfo(CODESET), "UTF-8"), "the C locale's codeset is not UTF-8");
  checks.check(MB_CUR_MAX == 4, "MB_CUR_MAX is not 4");

  auto e = decode("\xc3\xa9", 2);
  checks.check(e.result == 2 && e.character == 0xe9, "mbrtowc() did not decode e acute");
  auto smile = decode("\xf0\x9f\x98\x80", 4);
  checks.check(smile.result == 4 && smile.character == 0x1f600, "mbrtowc() did not decode U+1F600");
  checks.check(decode("\xc3", 1).result == static_cast<size_t>(-2),
               "a truncated sequence was not reported as incomplete");

  errno = 0;
  checks.check(decode("\xff", 1).result == static_cast<size_t>(-1) && errno == EILSEQ,
               "an invalid byte was not EILSEQ");
  checks.check(decode("\xc0\xaf", 2).result == static_cast<size_t>(-1),
               "an overlong encoding was accepted");
  checks.check(decode("\xed\xa0\x80", 3).result == static_cast<size_t>(-1),
               "an encoded surrogate was accepted");

  char bytes[MB_LEN_MAX] = {};
  mbstate_t state{};
  checks.check(wcrtomb(bytes, 0x1f600, &state) == 4 && !memcmp(bytes, "\xf0\x9f\x98\x80", 4),
               "wcrtomb() did not encode U+1F600");

  char printed[16] = {};
  snprintf(printed, sizeof(printed), "%ls", L"été");
  checks.check(!strcmp(printed, "\xc3\xa9t\xc3\xa9"), "printf %ls did not write UTF-8");
}

void classes(Checks &checks) {
  checks.check(iswalpha(0xe9) && iswlower(0xe9) && iswupper(0xc9), "e acute is not a letter");
  checks.check(towupper(0xe9) == 0xc9 && towlower(0xc9) == 0xe9, "e acute does not change case");
  checks.check(towlower(0x130) == 'i' && towlower(0x212a) == 'k', "simple lowercase mappings");
  checks.check(iswalpha(0x4e00) && !iswpunct(0x4e00), "an ideograph is not a letter");
  checks.check(!iswdigit(0x660) && iswalnum(0x660), "only 0 to 9 may be digits");
  checks.check(iswspace(0x3000) && !iswspace(0xa0), "spaces");
  checks.check(iswprint(0xe0b0) && iswprint(0x1f600), "private use and emoji print");
  checks.check(!iswprint(0x378) && !iswprint(0x85), "unassigned and control characters print");

  // A byte above 0x7f is part of a character, not one.
  checks.check(!isalpha(0xe9) && toupper(0xe9) == 0xe9, "a byte above 0x7f has a class");
}

void widths(Checks &checks) {
  checks.check(wcwidth('A') == 1 && wcwidth(0) == 0 && wcwidth(7) == -1, "ASCII widths");
  checks.check(wcwidth(0x301) == 0 && wcwidth(0x200d) == 0, "combining marks take a column");
  checks.check(wcwidth(0x4e00) == 2 && wcwidth(0x1f600) == 2 && wcwidth(0xff21) == 2,
               "wide characters do not take two columns");
  checks.check(wcwidth(0xe0b0) == 1, "a private use symbol does not take one column");
  checks.check(wcwidth(0x378) == -1, "an unassigned code point has a width");
  checks.check(wcswidth(L"日本", 2) == 4, "wcswidth() did not add two wide characters");
}

// libc++'s wchar_t side, which reaches the C library's wide *_l functions and conversions.
void wide(Checks &checks) {
  std::wstring text = L"Été 日本";
  checks.check(text.size() == 6 && text[0] == 0xc9 && text[4] == 0x65e5,
               "a wide string does not hold one element per character");
  checks.check(std::to_wstring(42) == L"42" && std::stoi(std::wstring(L"-17")) == -17,
               "wide numbers did not convert");

  std::wostringstream written;
  written << L"π≈" << 3.25 << L' ' << 255;
  checks.check(written.str() == L"π≈3.25 255", "a wide stream did not format");
  std::wistringstream read(L"  12 été");
  int number = 0;
  std::wstring word;
  read >> number >> word;
  checks.check(number == 12 && word == L"été", "a wide stream did not parse");

  // The classic locale's wide ctype facet knows only ASCII, as the standard has it; a named one
  // asks the C library.
  std::locale utf8("C.UTF-8");
  auto &ctype = std::use_facet<std::ctype<wchar_t>>(utf8);
  checks.check(ctype.is(std::ctype_base::alpha, 0xe9) && ctype.is(std::ctype_base::space, 0x3000),
               "the wide ctype facet did not classify beyond ASCII");
  checks.check(ctype.toupper(0xe9) == 0xc9 && ctype.tolower(0xc9) == 0xe9,
               "the wide ctype facet did not change case");
  checks.check(ctype.narrow(0xe9, '?') == '?' && ctype.widen('x') == L'x',
               "the wide ctype facet narrowed a character that is not one byte");

  using Codecvt = std::codecvt<wchar_t, char, mbstate_t>;
  auto &codecvt = std::use_facet<Codecvt>(utf8);
  const char bytes[] = "\xc3\xa9\xf0\x9f\x98\x80";
  wchar_t decoded[4] = {};
  mbstate_t state{};
  const char *from = nullptr;
  wchar_t *to = nullptr;
  auto result = codecvt.in(state, bytes, bytes + 6, from, decoded, decoded + 4, to);
  checks.check(result == Codecvt::ok && to - decoded == 2 && decoded[0] == 0xe9 &&
                   decoded[1] == 0x1f600,
               "the codecvt facet did not decode UTF-8");
  char encoded[8] = {};
  state = {};
  const wchar_t *wideFrom = nullptr;
  char *narrowTo = nullptr;
  result = codecvt.out(state, decoded, decoded + 2, wideFrom, encoded, encoded + 8, narrowTo);
  checks.check(result == Codecvt::ok && narrowTo - encoded == 6 && !memcmp(encoded, bytes, 6),
               "the codecvt facet did not encode UTF-8");

  // The classic locale's conversion, which a wide file stream uses unless imbued with another.
  const char *path = "/tmp/unicode-wide.txt";
  {
    std::wofstream file(path);
    file << L"été 😀\n";
  }
  std::ifstream narrow(path);
  std::string line;
  std::getline(narrow, line);
  checks.check(line == "\xc3\xa9t\xc3\xa9 \xf0\x9f\x98\x80",
               "a wide file stream did not write UTF-8");
  std::wifstream file(path);
  std::wstring wideLine;
  std::getline(file, wideLine);
  checks.check(wideLine == L"été 😀", "a wide file stream did not read UTF-8");
  unlink(path);

  auto &collate = std::use_facet<std::collate<wchar_t>>(utf8);
  std::wstring a = L"abc", b = L"abd";
  checks.check(collate.compare(a.data(), a.data() + 3, b.data(), b.data() + 3) < 0,
               "the wide collate facet did not order");

  // A regular expression takes its classes from the global locale when it is made: libc++'s
  // assign() builds a new one, which drops a locale imbued before it.
  auto previous = std::locale::global(utf8);
  std::wregex pattern(L"\\w+$");
  std::locale::global(previous);
  std::wsmatch match;
  checks.check(std::regex_search(text, match, pattern) && match.str() == L"日本",
               "a wide regular expression did not match");
}

void names(Checks &checks) {
  auto selects = [&](const char *name, const char *reported) {
    auto *result = setlocale(LC_ALL, name);
    bool okay = result && !strcmp(result, reported) && !strcmp(nl_langinfo(CODESET), "UTF-8");
    if (!okay) {
      base::logError("setlocale(LC_ALL, \"%s\") gave %s.", name, result ? result : "null");
    }
    checks.check(okay, "a UTF-8 locale name was refused");
  };
  selects("C.UTF-8", "C.UTF-8");
  selects("C.utf8", "C.utf8");
  selects("en_US.UTF-8", "en_US.UTF-8");
  selects("en_US.utf8@euro", "en_US.utf8@euro");
  checks.check(!strcmp(setlocale(LC_CTYPE, nullptr), "en_US.utf8@euro"),
               "a category did not keep its name");

  checks.check(!setlocale(LC_ALL, "en_US.ISO-8859-1"), "a legacy codeset was selected");
  checks.check(!setlocale(LC_ALL, "fr_FR"), "a name without a codeset was selected");
  checks.check(!strcmp(nl_langinfo(CODESET), "UTF-8"), "a refused name changed the codeset");

  // The environment, as setlocale(LC_ALL, "") reads it at a program's start.
  setenv("LANG", "C.UTF-8", 1);
  auto *chosen = setlocale(LC_ALL, "");
  checks.check(chosen && !strcmp(chosen, "C.UTF-8"), "LANG=C.UTF-8 was not selected");
  setenv("LANG", "de_DE.ISO-8859-15", 1);
  checks.check(!setlocale(LC_ALL, ""), "LANG naming a legacy codeset was selected");
  unsetenv("LANG");

  selects("C", "C");
}

// Whether `directory` lists exactly `name`.
bool lists(const std::string &directory, const char *name) {
  auto *listing = opendir(directory.c_str());
  if (!listing) {
    return false;
  }
  bool found = false;
  while (auto *entry = readdir(listing)) {
    found = found || !strcmp(entry->d_name, name);
  }
  closedir(listing);
  return found;
}

void namesOn(Checks &checks, const std::string &root) {
  const auto directory = root + "/unicode-names";
  const auto made = directory + "/\xc3\x89t\xc3\xa9.txt";      // Été.txt
  const auto otherCase = directory + "/\xc3\xa9T\xc3\x89.TXT"; // éTÉ.TXT
  const auto renamed = directory + "/\xe2\x84\xaa.txt";        // the Kelvin sign
  const auto legacy = directory + "/caf\xe9";                  // café in Latin-1

  // Left over from an interrupted run, on a volume that keeps its files.
  unlink(made.c_str());
  unlink(renamed.c_str());
  rmdir(directory.c_str());

  if (!checks.check(!mkdir(directory.c_str(), 0755), "making a directory for names failed")) {
    base::logError("Unicode names: mkdir %s said errno %d.", directory.c_str(), errno);
    return;
  }

  auto file = open(made.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
  checks.check(file >= 0, "a UTF-8 name was not created");
  if (file >= 0) {
    close(file);
  }
  checks.check(lists(directory, "\xc3\x89t\xc3\xa9.txt"), "a UTF-8 name was not listed as made");

  struct stat found{};
  checks.check(!stat(otherCase.c_str(), &found), "a name in another case beyond ASCII missed");
  errno = 0;
  checks.check(open(otherCase.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644) < 0 && errno == EEXIST,
               "a name differing only in case beyond ASCII was made beside it");

  errno = 0;
  checks.check(open(legacy.c_str(), O_CREAT | O_WRONLY, 0644) < 0 && errno == EILSEQ,
               "a Latin-1 name was not refused with EILSEQ");
  errno = 0;
  checks.check(mkdir(legacy.c_str(), 0755) && errno == EILSEQ,
               "a Latin-1 directory name was not refused with EILSEQ");
  errno = 0;
  checks.check(rename(made.c_str(), legacy.c_str()) && errno == EILSEQ,
               "renaming to a Latin-1 name was not refused with EILSEQ");

  // Folding changes the Kelvin sign's length in bytes; the name still matches k.
  checks.check(!rename(made.c_str(), renamed.c_str()), "renaming to a UTF-8 name failed");
  checks.check(!stat((directory + "/k.TXT").c_str(), &found), "the Kelvin sign did not match k");

  checks.check(!unlink(renamed.c_str()) && !rmdir(directory.c_str()),
               "the names could not be cleaned up");
}

// HarfBuzz shaping with an installed font. Shaping itself is tested on the build machine
// (ports/harfbuzz/harfbuzz_test.cpp); this checks the library loads and works here.
void shaping(Checks &checks) {
  std::ifstream file("/Desktop/Fonts/NotoSans-Regular.ttf", std::ios::binary);
  std::string font((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (!checks.check(!font.empty(), "Noto Sans could not be read")) {
    return;
  }

  auto *blob = hb_blob_create(font.data(), static_cast<unsigned>(font.size()),
                              HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  auto *face = hb_face_create(blob, 0);
  auto *shaper = hb_font_create(face);
  auto advance = [&](const char *text) {
    auto *buffer = hb_buffer_create();
    hb_buffer_add_utf8(buffer, text, -1, 0, -1);
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(shaper, buffer, nullptr, 0);
    unsigned count = 0;
    auto *positions = hb_buffer_get_glyph_positions(buffer, &count);
    auto first = count ? positions[0].x_advance : 0;
    hb_buffer_destroy(buffer);
    return first;
  };
  checks.check(advance("AV") < advance("AH"), "HarfBuzz did not kern A against V");
  hb_font_destroy(shaper);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
}

// Color emoji from the installed font, through drawing::Text's fallback: pixels neither white nor
// gray, which black text never makes.
void emoji(Checks &checks) {
  auto text = desktop::drawing::Text::open("Noto Sans", false, 24);
  if (!checks.check(text != nullptr, "Noto Sans is not installed")) {
    return;
  }
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(64, 40));
  surface->getCanvas()->clear(SK_ColorWHITE);
  text->draw(*surface->getCanvas(), "\xf0\x9f\x98\x80", 4, 30, SK_ColorBLACK);
  SkPixmap pixels;
  int colored = 0;
  if (surface->peekPixels(&pixels)) {
    for (int y = 0; y < 40; ++y) {
      for (int x = 0; x < 64; ++x) {
        auto color = pixels.getColor(x, y);
        colored +=
            SkColorGetR(color) != SkColorGetG(color) || SkColorGetG(color) != SkColorGetB(color);
      }
    }
  }
  checks.check(colored > 50, "an emoji was not drawn in color");
}

// ICU with the data installed on the system volume, which only the device has.
void breaking(Checks &checks) {
  checks.check(!strcmp(u_getDataDirectory(), "/Desktop/Data/ICU"), "ICU looks elsewhere for data");

  // A family joined by zero-width joiners, then a flag: two graphemes of seven code points.
  const char *text = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7"
                     "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8";
  UChar units[32] = {};
  int32_t length = 0;
  UErrorCode status = U_ZERO_ERROR;
  u_strFromUTF8(units, 32, &length, text, -1, &status);
  auto *iterator = ubrk_open(UBRK_CHARACTER, "", units, length, &status);
  if (!checks.check(U_SUCCESS(status), "ICU's break data did not open")) {
    base::logError("Unicode: ubrk_open said %s.", u_errorName(status));
    return;
  }
  int graphemes = 0;
  while (ubrk_next(iterator) != UBRK_DONE) {
    ++graphemes;
  }
  ubrk_close(iterator);
  checks.check(graphemes == 2, "ICU did not find two graphemes");
}

// ICU's internationalization library with a locale's own data from the installed package: German
// separators, and Swedish putting a with a ring after z.
void formatting(Checks &checks) {
  UErrorCode status = U_ZERO_ERROR;
  auto *format = unum_open(UNUM_DECIMAL, nullptr, 0, "de_DE", nullptr, &status);
  UChar units[32] = {};
  auto length = unum_formatDouble(format, 1234567.5, units, 32, nullptr, &status);
  unum_close(format);
  char text[64] = "";
  u_strToUTF8(text, sizeof(text), nullptr, units, length, &status);
  if (!checks.check(U_SUCCESS(status) && !strcmp(text, "1.234.567,5"),
                    "ICU did not format a German number")) {
    base::logError("Unicode: a German number was \"%s\" (%s).", text, u_errorName(status));
  }

  status = U_ZERO_ERROR;
  auto *collator = ucol_open("sv_SE", &status);
  auto order = ucol_strcollUTF8(collator, "z", -1, "\xc3\xa5r", -1, &status);
  ucol_close(collator);
  checks.check(U_SUCCESS(status) && order == UCOL_LESS, "ICU did not collate in Swedish");
}
} // namespace
} // namespace desktop::unicode_test

// HarfBuzz, ICU and the emoji font as installed. See shaping, breaking, formatting and emoji.
int useTextLibraries() {
  using namespace desktop::unicode_test;
  Checks checks;
  shaping(checks);
  breaking(checks);
  formatting(checks);
  emoji(checks);
  return checks.failures;
}

// File names on the volume at each root. See namesOn.
int useUnicodeNames(const std::vector<std::string> &roots) {
  using namespace desktop::unicode_test;
  Checks checks;
  for (const auto &root : roots) {
    auto before = checks.failures;
    namesOn(checks, root);
    if (checks.failures != before) {
      desktop::base::logError("Unicode names failed on %s.", root.c_str());
    }
  }
  return checks.failures;
}

int useUnicodeLocale() {
  using namespace desktop::unicode_test;
  Checks checks;
  codeset(checks);
  classes(checks);
  widths(checks);
  wide(checks);
  names(checks);
  return checks.failures;
}
