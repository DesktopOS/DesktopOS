/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Locale data from ICU's
 *   Desktop Locale Library
 **********************************************************/
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unicode/uloc.h>
#include <unicode/unistr.h>
#include <vector>

// Runs on the build machine over the data the image installs (ports/icu), which ICU_DATA names.
//
//   locale-data locales
//
// prints each locale the region settings offer, a line apiece: its BCP 47 tag, a tab, and its name
// in English, sorted by name. tools/region-schema.py puts them in the system.region schema. See
// library/locale.md.
namespace {

std::string utf8(const icu::UnicodeString &text) {
  std::string into;
  text.toUTF8String(into);
  return into;
}

struct Offered {
  std::string id; // ICU's: en_US, zh_Hans_CN
  std::string tag;
  std::string name;
};

// The locales with a country and no variant, whose names ICU has: what a person chooses among.
std::vector<Offered> offered() {
  std::vector<Offered> list;
  for (int32_t i = 0; i < uloc_countAvailable(); ++i) {
    const char *id = uloc_getAvailable(i);
    UErrorCode status = U_ZERO_ERROR;
    char country[8] = "";
    char variant[8] = "";
    uloc_getCountry(id, country, sizeof(country), &status);
    uloc_getVariant(id, variant, sizeof(variant), &status);
    if (U_FAILURE(status) || strlen(country) != 2 || variant[0]) {
      continue;
    }
    UChar name[160];
    auto length = uloc_getDisplayName(id, "en", name, 160, &status);
    if (status != U_ZERO_ERROR) {
      continue;
    }
    char tag[64];
    uloc_toLanguageTag(id, tag, sizeof(tag), true, &status);
    if (U_FAILURE(status)) {
      continue;
    }
    list.push_back({id, tag, utf8(icu::UnicodeString(name, length))});
  }
  std::sort(list.begin(), list.end(),
            [](const Offered &a, const Offered &b) { return a.name < b.name; });
  return list;
}

} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "locales")) {
    auto list = offered();
    if (list.empty()) {
      fprintf(stderr, "locale-data: ICU's data lists no locales; is ICU_DATA set?\n");
      return 1;
    }
    for (const auto &each : list) {
      printf("%s\t%s\n", each.tag.c_str(), each.name.c_str());
    }
    return 0;
  }
  fprintf(stderr, "usage: locale-data locales\n");
  return 2;
}
