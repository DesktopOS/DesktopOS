/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Collation
 *   Desktop Base Library
 **********************************************************/
#include <dlfcn.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <frg/mutex.hpp>
#include <mlibc/locale.hpp>
#include <mlibc/lock.hpp>

// strcoll, strxfrm, wcscoll and wcsxfrm, and their _l forms. In the C locale, and a UTF-8 locale
// named C, they are mlibc's, which compare code points. In a named locale they collate by the
// locale's rules in ICU, which the C library loads the first time one is needed: libicui18n.so and
// its data, so a program that never collates in a named locale never maps them. See
// library/locale.md#the-c-library.
//
// mlibc's functions are renamed __mlibc_* by tools/mlibc-overlay.py; the _l forms are the ones
// these fall back to.
extern "C" {
int __mlibc_strcoll_l(const char *a, const char *b, locale_t locale);
size_t __mlibc_strxfrm_l(char *__restrict dest, const char *__restrict src, size_t n,
                         locale_t locale);
int __mlibc_wcscoll_l(const wchar_t *a, const wchar_t *b, locale_t locale);
size_t __mlibc_wcsxfrm_l(wchar_t *__restrict dest, const wchar_t *__restrict src, size_t n,
                         locale_t locale);
}

namespace {

// ICU's collation functions, by their versioned names (ucol_open_78); see ports/icu/README.md.
struct Icu {
  using Open = void *(*)(const char *locale, int *status);
  using CompareUtf8 = int (*)(void *collator, const char *a, int32_t aLength, const char *b,
                              int32_t bLength, int *status);
  using Compare = int (*)(void *collator, const char16_t *a, int32_t aLength, const char16_t *b,
                          int32_t bLength);
  using SortKey = int32_t (*)(void *collator, const char16_t *text, int32_t length, uint8_t *key,
                              int32_t size);

  Open open = nullptr;
  CompareUtf8 compareUtf8 = nullptr;
  Compare compare = nullptr;
  SortKey sortKey = nullptr;
};

FutexLock collatorLock;
bool icuTried = false;
Icu icu;

// The collators made so far, by the language and territory they were made for. A program uses one
// or two; the list is never pruned.
struct Made {
  char name[64];
  void *collator;
};
constexpr size_t kMadeLimit = 16;
Made made[kMadeLimit];
size_t madeCount = 0;

bool loadIcu() {
  if (icuTried) {
    return icu.open;
  }
  icuTried = true;
  void *library = dlopen("libicui18n.so", RTLD_NOW | RTLD_LOCAL);
  if (!library) {
    return false;
  }
  auto find = [library](const char *name) {
    char versioned[64];
    snprintf(versioned, sizeof(versioned), "%s_%s", name, DESKTOP_ICU_VERSION);
    return dlsym(library, versioned);
  };
  Icu found;
  found.open = reinterpret_cast<Icu::Open>(find("ucol_open"));
  found.compareUtf8 = reinterpret_cast<Icu::CompareUtf8>(find("ucol_strcollUTF8"));
  found.compare = reinterpret_cast<Icu::Compare>(find("ucol_strcoll"));
  found.sortKey = reinterpret_cast<Icu::SortKey>(find("ucol_getSortKey"));
  if (found.open && found.compareUtf8 && found.compare && found.sortKey) {
    icu = found;
  }
  return icu.open;
}

// Whether a locale name is the C locale's: C, POSIX, or either with a codeset or modifier.
bool cName(const char *name) {
  size_t length = strcspn(name, ".@");
  return (length == 1 && name[0] == 'C') || (length == 5 && !strncmp(name, "POSIX", 5));
}

// The collator for a locale's LC_COLLATE, or null when mlibc's collation applies.
void *collatorFor(mlibc::localeinfo *locale) {
  const char *name = locale->collate.localeName.data();
  if (!name || cName(name)) {
    return nullptr;
  }
  // ICU's locale is the language and territory; the codeset and hour cycle mean nothing to it.
  char wanted[64];
  size_t length = strcspn(name, ".@");
  if (length >= sizeof(wanted)) {
    return nullptr;
  }
  memcpy(wanted, name, length);
  wanted[length] = '\0';

  frg::unique_lock guard(collatorLock);
  for (size_t i = 0; i < madeCount; ++i) {
    if (!strcmp(made[i].name, wanted)) {
      return made[i].collator;
    }
  }
  if (madeCount == kMadeLimit || !loadIcu()) {
    return nullptr;
  }
  int status = 0;
  void *collator = icu.open(wanted, &status);
  if (status > 0) {
    collator = nullptr;
  }
  strcpy(made[madeCount].name, wanted);
  made[madeCount].collator = collator;
  ++madeCount;
  return collator;
}

mlibc::localeinfo *infoOf(locale_t locale) { return reinterpret_cast<mlibc::localeinfo *>(locale); }

int sign(int order) { return order < 0 ? -1 : order > 0 ? 1 : 0; }

// UTF-16 for ICU, from UTF-8 or wide characters, in a buffer the caller frees.
char16_t *utf16(const wchar_t *text, int32_t &length) {
  size_t count = wcslen(text);
  auto *into = static_cast<char16_t *>(malloc((count * 2 + 1) * sizeof(char16_t)));
  if (!into) {
    return nullptr;
  }
  length = 0;
  for (size_t i = 0; i < count; ++i) {
    auto c = static_cast<uint32_t>(text[i]);
    if (c >= 0x10000 && c <= 0x10FFFF) {
      c -= 0x10000;
      into[length++] = static_cast<char16_t>(0xD800 | c >> 10);
      into[length++] = static_cast<char16_t>(0xDC00 | (c & 0x3FF));
    } else {
      into[length++] = static_cast<char16_t>(c <= 0xFFFF ? c : 0xFFFD);
    }
  }
  into[length] = 0;
  return into;
}

char16_t *utf16(const char *text, int32_t &length) {
  size_t count = mbstowcs(nullptr, text, 0);
  if (count == static_cast<size_t>(-1)) {
    return nullptr;
  }
  auto *wide = static_cast<wchar_t *>(malloc((count + 1) * sizeof(wchar_t)));
  if (!wide) {
    return nullptr;
  }
  mbstowcs(wide, text, count + 1);
  auto *into = utf16(wide, length);
  free(wide);
  return into;
}

// The sort key of `text`, its length less its terminating zero, or -1 when ICU cannot make it.
template <typename Char> int32_t sortKey(void *collator, const Char *text, uint8_t *key, size_t n) {
  int32_t length = 0;
  auto *units = utf16(text, length);
  if (!units) {
    return -1;
  }
  int32_t size = n > INT32_MAX ? INT32_MAX : static_cast<int32_t>(n);
  auto needed = icu.sortKey(collator, units, length, key, size);
  free(units);
  return needed > 0 ? needed - 1 : -1;
}

} // namespace

extern "C" {

int strcoll_l(const char *a, const char *b, locale_t locale) {
  if (void *collator = collatorFor(infoOf(locale))) {
    int status = 0;
    int order = icu.compareUtf8(collator, a, -1, b, -1, &status);
    if (status <= 0) {
      return sign(order);
    }
  }
  return __mlibc_strcoll_l(a, b, locale);
}

int strcoll(const char *a, const char *b) {
  return strcoll_l(a, b, reinterpret_cast<locale_t>(mlibc::getActiveLocale()));
}

int wcscoll_l(const wchar_t *a, const wchar_t *b, locale_t locale) {
  if (void *collator = collatorFor(infoOf(locale))) {
    int32_t aLength = 0;
    int32_t bLength = 0;
    auto *a16 = utf16(a, aLength);
    auto *b16 = utf16(b, bLength);
    if (a16 && b16) {
      int order = icu.compare(collator, a16, aLength, b16, bLength);
      free(a16);
      free(b16);
      return sign(order);
    }
    free(a16);
    free(b16);
  }
  return __mlibc_wcscoll_l(a, b, locale);
}

int wcscoll(const wchar_t *a, const wchar_t *b) {
  return wcscoll_l(a, b, reinterpret_cast<locale_t>(mlibc::getActiveLocale()));
}

// A sort key has no zero but its last byte, so it is a string strcmp orders as the collator does.
size_t strxfrm_l(char *__restrict dest, const char *__restrict src, size_t n, locale_t locale) {
  if (void *collator = collatorFor(infoOf(locale))) {
    auto length = sortKey(collator, src, reinterpret_cast<uint8_t *>(dest), n);
    if (length >= 0) {
      return static_cast<size_t>(length);
    }
  }
  return __mlibc_strxfrm_l(dest, src, n, locale);
}

size_t strxfrm(char *__restrict dest, const char *__restrict src, size_t n) {
  return strxfrm_l(dest, src, n, reinterpret_cast<locale_t>(mlibc::getActiveLocale()));
}

// The same key a byte to a wide character, so wcscmp orders the result as strcmp orders the key.
size_t wcsxfrm_l(wchar_t *__restrict dest, const wchar_t *__restrict src, size_t n,
                 locale_t locale) {
  if (void *collator = collatorFor(infoOf(locale))) {
    auto length = sortKey(collator, src, nullptr, 0);
    if (length >= 0) {
      if (static_cast<size_t>(length) < n) {
        auto *key = static_cast<uint8_t *>(malloc(static_cast<size_t>(length) + 1));
        if (key && sortKey(collator, src, key, static_cast<size_t>(length) + 1) == length) {
          for (int32_t i = 0; i <= length; ++i) {
            dest[i] = key[i];
          }
          free(key);
          return static_cast<size_t>(length);
        }
        free(key);
      } else {
        return static_cast<size_t>(length);
      }
    }
  }
  return __mlibc_wcsxfrm_l(dest, src, n, locale);
}

size_t wcsxfrm(wchar_t *__restrict dest, const wchar_t *__restrict src, size_t n) {
  return wcsxfrm_l(dest, src, n, reinterpret_cast<locale_t>(mlibc::getActiveLocale()));
}

} // extern "C"
