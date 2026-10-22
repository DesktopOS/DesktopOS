/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Locale data from ICU's
 *   Desktop Locale Library
 **********************************************************/
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unicode/decimfmt.h>
#include <unicode/dtfmtsym.h>
#include <unicode/dtptngen.h>
#include <unicode/locid.h>
#include <unicode/numfmt.h>
#include <unicode/ucurr.h>
#include <unicode/uloc.h>
#include <unicode/ulocdata.h>
#include <unicode/unistr.h>
#include <unicode/uvernum.h>
#include <vector>

// Runs on the build machine over the data the image installs (ports/icu), which ICU_DATA names.
//
//   locale-data locales
//
// prints each locale the region settings offer, a line apiece: its BCP 47 tag, a tab, and its name
// in English, sorted by name. tools/region-schema.py puts them in the system.region schema.
//
//   locale-data archive OUTPUT
//
// writes the C library's locales: a locale archive in glibc's format, which mlibc reads, with the
// time, number, money, message, paper, measurement, name, address, telephone and identification
// conventions of each locale offered, under its POSIX name and with each hour cycle. See
// library/locale.md#the-c-library.
namespace {

std::string utf8(const icu::UnicodeString &text) {
  std::string into;
  text.toUTF8String(into);
  return into;
}

void failIf(UErrorCode status, const char *what) {
  if (U_FAILURE(status)) {
    fprintf(stderr, "locale-data: %s: %s\n", what, u_errorName(status));
    exit(1);
  }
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

// glibc's category numbers, which mlibc keeps.
enum Category : int {
  kCtype = 0,
  kNumeric = 1,
  kTime = 2,
  kCollate = 3,
  kMonetary = 4,
  kMessages = 5,
  kPaper = 7,
  kName = 8,
  kAddress = 9,
  kTelephone = 10,
  kMeasurement = 11,
  kIdentification = 12,
  kCategories = 13,
};

uint32_t magicOf(int category) {
  return category == kCollate ? 0x20051014u ^ category
         : category == kCtype ? 0x20090720u ^ category
                              : 0x20031115u ^ category;
}

void append32(std::string &into, uint32_t value) {
  into.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

// One category as a locale file has it: its magic, the number of items, each item's offset from
// the start, then the items. mlibc's parsers (locale-archive-parsing.hpp) read them in order.
class Items {
public:
  explicit Items(int category) : category_(category) {}

  Items &text(const std::string &value) {
    items_.push_back(value + '\0');
    return *this;
  }
  Items &bytes(const std::string &value) {
    items_.push_back(value);
    return *this;
  }
  Items &word(uint32_t value) {
    std::string item;
    append32(item, value);
    items_.push_back(item);
    return *this;
  }
  Items &byte(uint8_t value) {
    items_.push_back(std::string(1, static_cast<char>(value)));
    return *this;
  }

  std::string finish() const {
    std::string blob;
    append32(blob, magicOf(category_));
    append32(blob, static_cast<uint32_t>(items_.size()));
    auto offset = static_cast<uint32_t>(8 + 4 * items_.size());
    for (const auto &item : items_) {
      append32(blob, offset);
      offset += static_cast<uint32_t>(item.size());
    }
    for (const auto &item : items_) {
      blob += item;
    }
    return blob;
  }

private:
  int category_;
  std::vector<std::string> items_;
};

// A CLDR date pattern as a strftime() format: y as %Y, MMM as %b, h as %-I and so on, quoted text
// as itself and % doubled. Fields strftime has no conversion for, such as eras, are left out.
std::string strftimeOf(const icu::UnicodeString &pattern) {
  std::string format;
  auto literal = [&format](UChar32 c) {
    if (c == '%') {
      format += "%%";
    } else {
      format += utf8(icu::UnicodeString(c));
    }
  };
  for (int32_t i = 0; i < pattern.length();) {
    UChar32 c = pattern.char32At(i);
    if (c == '\'') {
      if (pattern.char32At(i + 1) == '\'') {
        format += '\'';
        i += 2;
        continue;
      }
      ++i;
      while (i < pattern.length() && pattern.char32At(i) != '\'') {
        literal(pattern.char32At(i));
        i += U16_LENGTH(pattern.char32At(i));
      }
      ++i;
      continue;
    }
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
      literal(c);
      i += U16_LENGTH(c);
      continue;
    }
    int count = 0;
    while (i < pattern.length() && pattern.char32At(i) == c) {
      ++count;
      ++i;
    }
    switch (c) {
    case 'y':
    case 'u':
    case 'r':
      format += count == 2 ? "%y" : "%Y";
      break;
    case 'M':
    case 'L':
      format += count == 1 ? "%-m" : count == 2 ? "%m" : count == 3 ? "%b" : "%B";
      break;
    case 'd':
      format += count == 1 ? "%-d" : "%d";
      break;
    case 'E':
    case 'c':
    case 'e':
      format += count <= 3 ? "%a" : "%A";
      break;
    case 'a':
    case 'b':
    case 'B':
      format += "%p";
      break;
    case 'h':
    case 'K':
      format += count == 1 ? "%-I" : "%I";
      break;
    case 'H':
    case 'k':
      format += count == 1 ? "%-H" : "%H";
      break;
    case 'm':
      format += count == 1 ? "%-M" : "%M";
      break;
    case 's':
      format += count == 1 ? "%-S" : "%S";
      break;
    case 'z':
    case 'Z':
    case 'v':
    case 'V':
    case 'O':
    case 'X':
    case 'x':
      format += "%Z";
      break;
    case 'D':
      format += "%j";
      break;
    default:
      break;
    }
  }
  // Leaving a field out can leave the separators around it at the ends.
  auto first = format.find_first_not_of(" ,");
  auto last = format.find_last_not_of(" ,");
  return first == std::string::npos ? std::string() : format.substr(first, last - first + 1);
}

std::string patternFor(icu::DateTimePatternGenerator &generator, const char *skeleton) {
  UErrorCode status = U_ZERO_ERROR;
  auto pattern = generator.getBestPattern(icu::UnicodeString(skeleton), status);
  failIf(status, skeleton);
  return strftimeOf(pattern);
}

// LC_TIME, with the hour cycle `cycle` names (h12 or h23), or the locale's when it is empty.
std::string timeCategory(const std::string &id, const std::string &cycle) {
  UErrorCode status = U_ZERO_ERROR;
  icu::Locale locale(id.c_str());
  icu::DateFormatSymbols symbols(locale, status);
  failIf(status, "date symbols");
  icu::Locale cycled(locale);
  if (!cycle.empty()) {
    cycled.setKeywordValue("hours", cycle.c_str(), status);
  }
  std::unique_ptr<icu::DateTimePatternGenerator> generator(
      icu::DateTimePatternGenerator::createInstance(cycled, status));
  failIf(status, "pattern generator");

  Items items(kTime);
  int32_t count = 0;
  using Symbols = icu::DateFormatSymbols;
  const auto *abbreviatedDays = symbols.getWeekdays(count, Symbols::FORMAT, Symbols::ABBREVIATED);
  for (int i = 1; i <= 7; ++i) {
    items.text(utf8(abbreviatedDays[i]));
  }
  const auto *days = symbols.getWeekdays(count, Symbols::FORMAT, Symbols::WIDE);
  for (int i = 1; i <= 7; ++i) {
    items.text(utf8(days[i]));
  }
  const auto *abbreviatedMonths = symbols.getMonths(count, Symbols::FORMAT, Symbols::ABBREVIATED);
  for (int i = 0; i < 12; ++i) {
    items.text(utf8(abbreviatedMonths[i]));
  }
  const auto *months = symbols.getMonths(count, Symbols::FORMAT, Symbols::WIDE);
  for (int i = 0; i < 12; ++i) {
    items.text(utf8(months[i]));
  }
  const auto *periods = symbols.getAmPmStrings(count);
  items.text(utf8(periods[0])).text(utf8(periods[1]));
  items.text(patternFor(*generator, "yMMMEdjms"));
  items.text(patternFor(*generator, "yMd"));
  items.text(patternFor(*generator, "jms"));
  icu::Locale twelve(locale);
  twelve.setKeywordValue("hours", "h12", status);
  std::unique_ptr<icu::DateTimePatternGenerator> twelveHour(
      icu::DateTimePatternGenerator::createInstance(twelve, status));
  failIf(status, "12-hour pattern generator");
  items.text(patternFor(*twelveHour, "hms"));
  // No era, era year, era formats or alternative digits: ERA to ERA_T_FMT.
  for (int i = 0; i < 6; ++i) {
    items.text("");
  }
  return items.finish();
}

// Latin digits' symbols, whatever digits the locale writes numbers in: the C library prints 0 to 9.
icu::Locale latinDigits(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  icu::Locale locale(id.c_str());
  locale.setKeywordValue("numbers", "latn", status);
  return locale;
}

uint32_t firstCodePoint(const std::string &text) {
  return text.empty() ? 0 : static_cast<uint32_t>(icu::UnicodeString::fromUTF8(text).char32At(0));
}

std::string grouping(const icu::DecimalFormat *format) {
  std::string sizes;
  if (!format || !format->isGroupingUsed() || format->getGroupingSize() <= 0) {
    return sizes;
  }
  sizes += static_cast<char>(format->getGroupingSize());
  auto secondary = format->getSecondaryGroupingSize();
  if (secondary > 0 && secondary != format->getGroupingSize()) {
    sizes += static_cast<char>(secondary);
  }
  return sizes;
}

std::string numericCategory(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  auto locale = latinDigits(id);
  icu::DecimalFormatSymbols symbols(locale, status);
  failIf(status, "number symbols");
  std::unique_ptr<icu::NumberFormat> format(icu::NumberFormat::createInstance(locale, status));
  failIf(status, "number format");
  auto point = utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kDecimalSeparatorSymbol));
  auto thousands = utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kGroupingSeparatorSymbol));
  Items items(kNumeric);
  items.text(point).text(thousands);
  items.text(grouping(dynamic_cast<icu::DecimalFormat *>(format.get())));
  items.word(firstCodePoint(point)).word(firstCodePoint(thousands));
  items.text("UTF-8");
  return items.finish();
}

std::string monetaryCategory(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  auto locale = latinDigits(id);
  std::unique_ptr<icu::NumberFormat> format(
      icu::NumberFormat::createCurrencyInstance(locale, status));
  failIf(status, "currency format");
  auto *decimal = dynamic_cast<icu::DecimalFormat *>(format.get());
  const auto &symbols = *decimal->getDecimalFormatSymbols();
  auto symbol = utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kCurrencySymbol));
  auto international = utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kIntlCurrencySymbol));

  // Where the symbol goes, and whether a space parts it from the number, by the pattern.
  icu::UnicodeString pattern;
  decimal->toPattern(pattern);
  auto end = pattern.indexOf(u';');
  if (end >= 0) {
    pattern.truncate(end);
  }
  auto sign = pattern.indexOf(u'¤');
  auto digits = pattern.indexOf(u'#') >= 0 ? pattern.indexOf(u'#') : pattern.indexOf(u'0');
  bool precedes = sign >= 0 && digits >= 0 && sign < digits;
  bool spaced = false;
  if (sign >= 0 && digits >= 0) {
    auto from = std::min(sign, digits);
    auto to = std::max(sign, digits);
    for (auto i = from; i < to; ++i) {
      auto c = pattern.charAt(i);
      spaced = spaced || c == u' ' || c == u' ' || c == u' ';
    }
  }
  int fraction = 2;
  if (const char16_t *code = format->getCurrency(); code && *code) {
    fraction = ucurr_getDefaultFractionDigits(code, &status);
  }

  Items items(kMonetary);
  items.text(international.empty() ? std::string() : international + " ");
  items.text(symbol);
  items.text(utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kMonetarySeparatorSymbol)));
  items.text(utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kMonetaryGroupingSeparatorSymbol)));
  items.text(grouping(decimal));
  items.text("").text(utf8(symbols.getSymbol(icu::DecimalFormatSymbols::kMinusSignSymbol)));
  items.byte(static_cast<uint8_t>(fraction)).byte(static_cast<uint8_t>(fraction));
  // p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space, then the signs before both the
  // number and the symbol.
  items.byte(precedes).byte(spaced).byte(precedes).byte(spaced).byte(1).byte(1);
  items.text((precedes ? "-" : "+") + symbol);
  items.byte(precedes).byte(precedes).byte(spaced).byte(spaced).byte(1).byte(1);
  return items.finish();
}

std::string messagesCategory() {
  Items items(kMessages);
  items.text("^[+1yY]").text("^[-0nN]").text("yes").text("no").text("UTF-8");
  return items.finish();
}

std::string paperCategory(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  int32_t height = 297;
  int32_t width = 210;
  ulocdata_getPaperSize(id.c_str(), &height, &width, &status);
  Items items(kPaper);
  items.word(static_cast<uint32_t>(height)).word(static_cast<uint32_t>(width)).text("UTF-8");
  return items.finish();
}

std::string measurementCategory(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  auto system = ulocdata_getMeasurementSystem(id.c_str(), &status);
  Items items(kMeasurement);
  items.byte(system == UMS_US ? 2 : 1).text("UTF-8");
  return items.finish();
}

std::string nameCategory() {
  Items items(kName);
  items.text("%d%t%g%t%m%t%f");
  for (int i = 0; i < 5; ++i) {
    items.text("");
  }
  items.text("UTF-8");
  return items.finish();
}

std::string addressCategory(const std::string &id) {
  icu::Locale locale(id.c_str());
  icu::UnicodeString country;
  icu::UnicodeString language;
  Items items(kAddress);
  items.text("%a%N%f%N%d%N%b%N%s %h %e %r%N%C-%z %T%N%c%N");
  items.text(utf8(locale.getDisplayCountry(locale, country))).text("");
  items.text(locale.getCountry()).text(locale.getISO3Country()).text("").word(0).text("");
  items.text(utf8(locale.getDisplayLanguage(locale, language)));
  items.text(locale.getLanguage()).text(locale.getISO3Language()).text(locale.getISO3Language());
  items.text("UTF-8");
  return items.finish();
}

std::string telephoneCategory() {
  Items items(kTelephone);
  items.text("+%c %a %l").text("").text("").text("").text("UTF-8");
  return items.finish();
}

std::string identificationCategory(const Offered &each) {
  icu::Locale locale(each.id.c_str());
  icu::UnicodeString country;
  icu::UnicodeString language;
  Items items(kIdentification);
  items.text(each.name + " locale").text("Unicode CLDR, through ICU " U_ICU_VERSION);
  for (int i = 0; i < 5; ++i) {
    items.text("");
  }
  items.text(utf8(locale.getDisplayLanguage(icu::Locale::getEnglish(), language)));
  items.text(utf8(locale.getDisplayCountry(icu::Locale::getEnglish(), country)));
  items.text("").text("").text("").text(U_ICU_DATA_VERSION).text("").text("i18n:2012");
  items.text("UTF-8");
  return items.finish();
}

// glibc's locale-archive: a header, a hash table of names, the names, a record per locale giving
// each category's place, and the categories, each stored once however many locales share it.
class Archive {
public:
  // A locale's categories, by number; empty for one it lacks, which the C library takes from the C
  // locale (LC_CTYPE and LC_COLLATE always).
  using Record = std::string[kCategories];

  void add(const std::vector<std::string> &names, const Record &record) {
    std::vector<std::pair<uint32_t, uint32_t>> places(kCategories);
    for (int category = 0; category < kCategories; ++category) {
      if (record[category].empty()) {
        continue;
      }
      auto [found, added] = stored_.try_emplace(record[category], data_.size());
      if (added) {
        data_ += record[category];
        while (data_.size() % 8) {
          data_ += '\0';
        }
      }
      places[category] = {static_cast<uint32_t>(found->second),
                          static_cast<uint32_t>(record[category].size())};
    }
    auto index = records_.size();
    records_.push_back(places);
    for (const auto &name : names) {
      if (named_.try_emplace(name, index).second) {
        order_.push_back(name);
      }
    }
  }

  std::string finish() const {
    constexpr uint32_t kMagic = 0xde020109;
    constexpr uint32_t kHeader = 14 * 4;
    constexpr uint32_t kRecord = 4 + kCategories * 8;
    auto size = static_cast<uint32_t>(prime(order_.size() * 2 + 3));

    std::string strings;
    std::vector<uint32_t> nameAt;
    auto stringsAt = kHeader + size * 12;
    for (const auto &name : order_) {
      nameAt.push_back(stringsAt + static_cast<uint32_t>(strings.size()));
      strings += name + '\0';
    }
    while (strings.size() % 8) {
      strings += '\0';
    }
    auto recordsAt = stringsAt + static_cast<uint32_t>(strings.size());
    auto dataAt = recordsAt + static_cast<uint32_t>(records_.size()) * kRecord;

    std::vector<uint32_t> table(size * 3, 0);
    std::vector<uint32_t> references(records_.size(), 0);
    for (size_t i = 0; i < order_.size(); ++i) {
      const auto &name = order_[i];
      auto hash = hashOf(name);
      auto at = hash % size;
      auto step = 1 + hash % (size - 2);
      while (table[at * 3 + 1]) {
        at = (at + step) % size;
      }
      auto record = named_.at(name);
      table[at * 3] = hash;
      table[at * 3 + 1] = nameAt[i];
      table[at * 3 + 2] = recordsAt + static_cast<uint32_t>(record) * kRecord;
      ++references[record];
    }

    std::string archive;
    for (uint32_t value :
         {kMagic, 0u, kHeader, static_cast<uint32_t>(order_.size()), size, stringsAt,
          static_cast<uint32_t>(strings.size()), static_cast<uint32_t>(strings.size()), recordsAt,
          static_cast<uint32_t>(records_.size()), static_cast<uint32_t>(records_.size()), dataAt,
          0u, 0u}) {
      append32(archive, value);
    }
    for (auto value : table) {
      append32(archive, value);
    }
    archive += strings;
    for (size_t record = 0; record < records_.size(); ++record) {
      append32(archive, references[record]);
      for (const auto &[offset, length] : records_[record]) {
        append32(archive, length ? dataAt + offset : 0);
        append32(archive, length);
      }
    }
    return archive + data_;
  }

private:
  // mlibc's nameHashVal, as glibc hashes names.
  static uint32_t hashOf(const std::string &name) {
    auto value = static_cast<uint32_t>(name.size());
    for (unsigned char c : name) {
      value = (value << 9) | (value >> 23);
      value += c;
    }
    return value ? value : ~0u;
  }

  static size_t prime(size_t at) {
    for (;; ++at) {
      bool composite = false;
      for (size_t d = 2; d * d <= at && !composite; ++d) {
        composite = at % d == 0;
      }
      if (!composite) {
        return at;
      }
    }
  }

  std::map<std::string, size_t> stored_;
  std::string data_;
  std::vector<std::vector<std::pair<uint32_t, uint32_t>>> records_;
  std::map<std::string, size_t> named_;
  std::vector<std::string> order_;
};

// The names a locale goes by: ICU's (zh_Hans_CN), and the language and country alone (zh_CN) when
// they are most likely to mean it.
std::vector<std::string> namesOf(const Offered &each, const std::set<std::string> &ids) {
  std::vector<std::string> names{each.id};
  icu::Locale locale(each.id.c_str());
  auto likely = [](const std::string &id) {
    UErrorCode status = U_ZERO_ERROR;
    icu::Locale expanded(id.c_str());
    expanded.addLikelySubtags(status);
    return std::string(expanded.getName());
  };
  auto plain = std::string(locale.getLanguage()) + "_" + locale.getCountry();
  icu::Locale full(each.id.c_str());
  UErrorCode status = U_ZERO_ERROR;
  full.addLikelySubtags(status);
  if (plain != each.id && !ids.count(plain) && likely(plain) == full.getName()) {
    names.push_back(plain);
  }
  return names;
}

int writeArchive(const char *output) {
  auto list = offered();
  std::set<std::string> ids;
  for (const auto &each : list) {
    ids.insert(each.id);
  }
  Archive archive;
  for (const auto &each : list) {
    Archive::Record record;
    record[kNumeric] = numericCategory(each.id);
    record[kMonetary] = monetaryCategory(each.id);
    record[kMessages] = messagesCategory();
    record[kPaper] = paperCategory(each.id);
    record[kName] = nameCategory();
    record[kAddress] = addressCategory(each.id);
    record[kTelephone] = telephoneCategory();
    record[kMeasurement] = measurementCategory(each.id);
    record[kIdentification] = identificationCategory(each);
    auto names = namesOf(each, ids);
    for (const char *cycle : {"", "h12", "h23"}) {
      record[kTime] = timeCategory(each.id, cycle);
      std::vector<std::string> cycled;
      for (const auto &name : names) {
        cycled.push_back(*cycle ? name + "@" + cycle : name);
      }
      archive.add(cycled, record);
    }
  }
  auto data = archive.finish();
  auto *file = fopen(output, "wb");
  if (!file || fwrite(data.data(), 1, data.size(), file) != data.size() || fclose(file)) {
    fprintf(stderr, "locale-data: could not write %s\n", output);
    return 1;
  }
  return 0;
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
  if (argc == 3 && !strcmp(argv[1], "archive")) {
    return writeArchive(argv[2]);
  }
  fprintf(stderr, "usage: locale-data locales | locale-data archive OUTPUT\n");
  return 2;
}
