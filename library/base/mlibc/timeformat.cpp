/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Writing and reading times
 *   Desktop Base Library
 **********************************************************/
#include "timeformat.h"

#include "zone.h"

#include <stdint.h>
#include <string.h>
#include <wctype.h>

// Every conversion POSIX and glibc define, with glibc's flags (_ - 0 ^ # and +), field widths, and
// the E and O modifiers, which read the era formats where a locale has them and otherwise change
// nothing. A conversion this does not know is copied as written, as glibc does, rather than
// failing.
namespace desktop::base::timeformat {

const Names kCNames = {
    {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"},
    {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"},
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
    {"January", "February", "March", "April", "May", "June", "July", "August", "September",
     "October", "November", "December"},
    "AM",
    "PM",
    "%a %b %e %H:%M:%S %Y",
    "%m/%d/%y",
    "%H:%M:%S",
    "%I:%M:%S %p",
    "",
    "",
    "",
};

namespace {

// A nested format, such as %c naming "%a %b %e %H:%M:%S %Y", can name others; no locale's formats
// go deeper than this, and a cycle stops here.
constexpr int kDepthLimit = 4;

// Code points from UTF-8, one at a time. A stray byte is taken as itself, so text that is not UTF-8
// still passes through unchanged.
uint32_t decode(const char *&text) {
  auto first = static_cast<unsigned char>(*text++);
  int more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC0 ? 1 : 0;
  if (first < 0xC0) {
    return first;
  }
  uint32_t value = first & (0x3F >> more);
  for (int i = 0; i < more; ++i) {
    auto next = static_cast<unsigned char>(*text);
    if ((next & 0xC0) != 0x80) {
      return first;
    }
    value = value << 6 | (next & 0x3F);
    ++text;
  }
  return value;
}

int encode(uint32_t value, char *into) {
  if (value < 0x80) {
    into[0] = static_cast<char>(value);
    return 1;
  }
  if (value < 0x800) {
    into[0] = static_cast<char>(0xC0 | value >> 6);
    into[1] = static_cast<char>(0x80 | (value & 0x3F));
    return 2;
  }
  if (value < 0x10000) {
    into[0] = static_cast<char>(0xE0 | value >> 12);
    into[1] = static_cast<char>(0x80 | (value >> 6 & 0x3F));
    into[2] = static_cast<char>(0x80 | (value & 0x3F));
    return 3;
  }
  into[0] = static_cast<char>(0xF0 | value >> 18);
  into[1] = static_cast<char>(0x80 | (value >> 12 & 0x3F));
  into[2] = static_cast<char>(0x80 | (value >> 6 & 0x3F));
  into[3] = static_cast<char>(0x80 | (value & 0x3F));
  return 4;
}

size_t characters(const char *text, size_t length) {
  size_t count = 0;
  for (const char *end = text + length; text < end;) {
    decode(text);
    ++count;
  }
  return count;
}

enum class Case { kKeep, kUpper, kLower };

// What the characters between % and the conversion asked for.
struct Spec {
  char pad = 0; // '0', ' ', '-' for none, or 0 for the conversion's own
  bool upper = false;
  bool swap = false;
  int width = -1;
  char modifier = 0;
  int colons = 0;
};

class Writer {
public:
  Writer(char *into, size_t size) : at_(into), left_(size) {}

  bool overflowed() const { return overflowed_; }
  size_t written() const { return written_; }

  void fail() {
    overflowed_ = true;
    left_ = 0;
  }

  void put(const char *text, size_t length) {
    if (length >= left_) {
      fail();
      return;
    }
    memcpy(at_, text, length);
    at_ += length;
    left_ -= length;
    written_ += length;
  }

  void repeat(char c, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      put(&c, 1);
    }
  }

  // Text padded on the left to the width, with spaces unless the 0 flag asks for zeros.
  void text(const char *value, size_t length, const Spec &spec, Case change) {
    if (spec.width > 0 && spec.pad != '-') {
      size_t shown = characters(value, length);
      if (shown < static_cast<size_t>(spec.width)) {
        repeat(spec.pad == '0' ? '0' : ' ', spec.width - shown);
      }
    }
    if (change == Case::kKeep) {
      put(value, length);
      return;
    }
    for (const char *end = value + length; value < end;) {
      auto c = decode(value);
      c = change == Case::kUpper ? towupper(c) : towlower(c);
      char bytes[4];
      put(bytes, encode(c, bytes));
    }
  }

  // A number at least `digits` wide by default, padded with `pad` unless a flag says otherwise.
  void number(int64_t value, int digits, char pad, const Spec &spec) {
    if (spec.pad) {
      pad = spec.pad;
    }
    int width = spec.width >= 0 ? spec.width : digits;
    if (pad == '-') {
      width = 0;
    }
    char text[24];
    int length = 0;
    uint64_t magnitude = value < 0 ? 0 - static_cast<uint64_t>(value) : value;
    do {
      text[sizeof(text) - 1 - length++] = static_cast<char>('0' + magnitude % 10);
      magnitude /= 10;
    } while (magnitude);
    int shown = length + (value < 0);
    if (pad == ' ' && shown < width) {
      repeat(' ', width - shown);
    }
    if (value < 0) {
      put("-", 1);
    }
    if (pad == '0' && shown < width) {
      repeat('0', width - shown);
    }
    put(text + sizeof(text) - length, length);
  }

private:
  char *at_;
  size_t left_;
  size_t written_ = 0;
  bool overflowed_ = false;
};

int64_t fullYear(const struct tm &fields) { return int64_t{fields.tm_year} + 1900; }

// The ISO 8601 week-numbering year and week of a date, whose week begins on Monday and whose first
// week holds the year's first Thursday.
int isoWeeks(int64_t year) {
  auto p = [](int64_t y) {
    return zone::floorModulo(
        y + zone::floorDivide(y, 4) - zone::floorDivide(y, 100) + zone::floorDivide(y, 400), 7);
  };
  return p(year) == 4 || p(year - 1) == 3 ? 53 : 52;
}

void isoWeek(const struct tm &fields, int64_t &year, int &week) {
  year = fullYear(fields);
  int weekday = (fields.tm_wday + 6) % 7;
  week = (fields.tm_yday - weekday + 10) / 7;
  if (week < 1) {
    --year;
    week = isoWeeks(year);
  } else if (week > isoWeeks(year)) {
    ++year;
    week = 1;
  }
}

const char *nameOf(const char *const *names, int count, int index) {
  return index >= 0 && index < count && names[index] ? names[index] : "?";
}

const char *orDefault(const char *value, const char *fallback) {
  return value && *value ? value : fallback;
}

void formatInto(Writer &out, const char *pattern, const struct tm &fields, const Names &names,
                int depth);

// A nested format as one piece, so the width and case flags apply to all of it, as glibc has them.
void nested(Writer &out, const char *pattern, const struct tm &fields, const Names &names,
            int depth, const Spec &spec) {
  if (depth >= kDepthLimit) {
    return;
  }
  char buffer[512];
  Writer inner(buffer, sizeof(buffer));
  formatInto(inner, pattern, fields, names, depth + 1);
  if (inner.overflowed()) {
    out.fail();
    return;
  }
  out.text(buffer, inner.written(), spec, spec.upper ? Case::kUpper : Case::kKeep);
}

bool allowed(char modifier, char conversion) {
  if (modifier == 'E') {
    return strchr("cCxXyY", conversion) != nullptr;
  }
  if (modifier == 'O') {
    return strchr("bBhdeHIkmMlSuUVwWy", conversion) != nullptr;
  }
  return true;
}

// One conversion, the spec before it already read. False when it is not one, which the caller then
// copies as written.
bool convert(Writer &out, char conversion, const Spec &spec, const struct tm &fields,
             const Names &names, int depth) {
  auto name = [&](const char *value, bool lowerOnSwap = false) {
    Case change = spec.upper  ? Case::kUpper
                  : spec.swap ? (lowerOnSwap ? Case::kLower : Case::kUpper)
                              : Case::kKeep;
    out.text(value, strlen(value), spec, change);
  };
  switch (conversion) {
  case 'a':
    name(nameOf(names.abbreviatedDays, 7, fields.tm_wday));
    return true;
  case 'A':
    name(nameOf(names.days, 7, fields.tm_wday));
    return true;
  case 'b':
  case 'h':
    name(nameOf(names.abbreviatedMonths, 12, fields.tm_mon));
    return true;
  case 'B':
    name(nameOf(names.months, 12, fields.tm_mon));
    return true;
  case 'c':
    nested(out,
           spec.modifier == 'E' ? orDefault(names.eraDateTime, names.dateTime) : names.dateTime,
           fields, names, depth, spec);
    return true;
  case 'C':
    out.number(zone::floorDivide(fullYear(fields), 100), 2, '0', spec);
    return true;
  case 'd':
    out.number(fields.tm_mday, 2, '0', spec);
    return true;
  case 'D':
    nested(out, "%m/%d/%y", fields, names, depth, spec);
    return true;
  case 'e':
    out.number(fields.tm_mday, 2, ' ', spec);
    return true;
  case 'F':
    nested(out, "%Y-%m-%d", fields, names, depth, spec);
    return true;
  case 'g':
  case 'G': {
    int64_t year;
    int week;
    isoWeek(fields, year, week);
    if (conversion == 'g') {
      out.number(zone::floorModulo(year, 100), 2, '0', spec);
    } else {
      out.number(year, 1, '0', spec);
    }
    return true;
  }
  case 'H':
    out.number(fields.tm_hour, 2, '0', spec);
    return true;
  case 'I':
  case 'l': {
    int hour = fields.tm_hour % 12;
    out.number(hour == 0 ? 12 : hour, 2, conversion == 'I' ? '0' : ' ', spec);
    return true;
  }
  case 'j':
    out.number(fields.tm_yday + 1, 3, '0', spec);
    return true;
  case 'k':
    out.number(fields.tm_hour, 2, ' ', spec);
    return true;
  case 'm':
    out.number(fields.tm_mon + 1, 2, '0', spec);
    return true;
  case 'M':
    out.number(fields.tm_min, 2, '0', spec);
    return true;
  case 'n':
    out.put("\n", 1);
    return true;
  case 'p':
    name(fields.tm_hour < 12 ? names.am : names.pm, true);
    return true;
  case 'P': {
    const char *value = fields.tm_hour < 12 ? names.am : names.pm;
    out.text(value, strlen(value), spec, spec.upper ? Case::kUpper : Case::kLower);
    return true;
  }
  case 'r':
    nested(out, orDefault(names.time12, "%I:%M:%S %p"), fields, names, depth, spec);
    return true;
  case 'R':
    nested(out, "%H:%M", fields, names, depth, spec);
    return true;
  case 's': {
    struct tm copy = fields;
    out.number(static_cast<int64_t>(mktime(&copy)), 1, '0', spec);
    return true;
  }
  case 'S':
    out.number(fields.tm_sec, 2, '0', spec);
    return true;
  case 't':
    out.put("\t", 1);
    return true;
  case 'T':
    nested(out, "%H:%M:%S", fields, names, depth, spec);
    return true;
  case 'u':
    out.number(fields.tm_wday == 0 ? 7 : fields.tm_wday, 1, '0', spec);
    return true;
  case 'U':
    out.number((fields.tm_yday + 7 - fields.tm_wday) / 7, 2, '0', spec);
    return true;
  case 'V': {
    int64_t year;
    int week;
    isoWeek(fields, year, week);
    out.number(week, 2, '0', spec);
    return true;
  }
  case 'w':
    out.number(fields.tm_wday, 1, '0', spec);
    return true;
  case 'W':
    out.number((fields.tm_yday + 7 - (fields.tm_wday + 6) % 7) / 7, 2, '0', spec);
    return true;
  case 'x':
    nested(out, spec.modifier == 'E' ? orDefault(names.eraDate, names.date) : names.date, fields,
           names, depth, spec);
    return true;
  case 'X':
    nested(out, spec.modifier == 'E' ? orDefault(names.eraTime, names.time) : names.time, fields,
           names, depth, spec);
    return true;
  case 'y':
    out.number(zone::floorModulo(fullYear(fields), 100), 2, '0', spec);
    return true;
  case 'Y':
    out.number(fullYear(fields), 1, '0', spec);
    return true;
  case 'z': {
    long offset = fields.tm_gmtoff;
    char text[16];
    char *at = text;
    *at++ = offset < 0 ? '-' : '+';
    unsigned long magnitude = offset < 0 ? -offset : offset;
    auto two = [&](unsigned long value) {
      *at++ = static_cast<char>('0' + value / 10 % 10);
      *at++ = static_cast<char>('0' + value % 10);
    };
    two(magnitude / 3600);
    if (spec.colons) {
      *at++ = ':';
    }
    two(magnitude / 60 % 60);
    if (spec.colons == 2) {
      *at++ = ':';
      two(magnitude % 60);
    }
    out.put(text, at - text);
    return true;
  }
  case 'Z':
    name(fields.tm_zone ? fields.tm_zone : "", true);
    return true;
  case '%':
    out.put("%", 1);
    return true;
  default:
    return false;
  }
}

void formatInto(Writer &out, const char *pattern, const struct tm &fields, const Names &names,
                int depth) {
  while (*pattern) {
    if (*pattern != '%') {
      const char *run = pattern;
      while (*pattern && *pattern != '%') {
        ++pattern;
      }
      out.put(run, pattern - run);
      continue;
    }
    const char *start = pattern++;
    Spec spec;
    for (;; ++pattern) {
      char c = *pattern;
      if (c == '_') {
        spec.pad = ' ';
      } else if (c == '-') {
        spec.pad = '-';
      } else if (c == '0' || c == '+') {
        spec.pad = '0';
      } else if (c == '^') {
        spec.upper = true;
      } else if (c == '#') {
        spec.swap = true;
      } else {
        break;
      }
    }
    if (*pattern >= '1' && *pattern <= '9') {
      spec.width = 0;
      while (*pattern >= '0' && *pattern <= '9') {
        if (spec.width < 1024) {
          spec.width = spec.width * 10 + (*pattern - '0');
        }
        ++pattern;
      }
    }
    if (*pattern == 'E' || *pattern == 'O') {
      spec.modifier = *pattern++;
    }
    while (*pattern == ':' && spec.colons < 2) {
      ++spec.colons;
      ++pattern;
    }
    char conversion = *pattern;
    if (!conversion) {
      out.put(start, pattern - start);
      return;
    }
    ++pattern;
    if ((spec.colons && conversion != 'z') || !allowed(spec.modifier, conversion) ||
        !convert(out, conversion, spec, fields, names, depth)) {
      out.put(start, pattern - start);
    }
  }
}

// What strptime has read, which decides the fields it works out at the end.
struct Read {
  bool century = false;
  int centuryValue = 0;
  bool shortYear = false;
  int shortYearValue = 0;
  bool year = false;
  bool hour12 = false;
  bool pm = false;
  bool month = false;
  bool monthDay = false;
  bool yearDay = false;
  bool weekDay = false;
  bool sundayWeek = false;
  bool mondayWeek = false;
  int week = 0;
  bool date = false;
};

bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

void skipSpace(const char *&input) {
  while (space(*input)) {
    ++input;
  }
}

// A decimal number of at most `digits` digits, after any white space, within the bounds.
bool readNumber(const char *&input, int digits, int64_t low, int64_t high, int64_t &value,
                bool sign = false) {
  skipSpace(input);
  const char *at = input;
  bool negative = false;
  if (sign && (*at == '+' || *at == '-')) {
    negative = *at++ == '-';
  }
  if (*at < '0' || *at > '9') {
    return false;
  }
  int64_t result = 0;
  for (int i = 0; i < digits && *at >= '0' && *at <= '9'; ++i) {
    result = result * 10 + (*at++ - '0');
  }
  if (negative) {
    result = -result;
  }
  if (result < low || result > high) {
    return false;
  }
  value = result;
  input = at;
  return true;
}

// How much of the input `name` matches, ignoring case, or 0.
size_t matches(const char *input, const char *name) {
  if (!name || !*name) {
    return 0;
  }
  const char *at = input;
  while (*name) {
    if (!*at) {
      return 0;
    }
    auto a = decode(at);
    auto b = decode(name);
    if (a != b && towlower(a) != towlower(b)) {
      return 0;
    }
  }
  return at - input;
}

// The longest of the names, full or abbreviated, the input begins with.
bool readName(const char *&input, const char *const *full, const char *const *abbreviated,
              int count, int &index) {
  skipSpace(input);
  size_t best = 0;
  for (int i = 0; i < count; ++i) {
    const char *candidates[] = {full[i], abbreviated[i]};
    for (const char *candidate : candidates) {
      if (auto length = matches(input, candidate); length > best) {
        best = length;
        index = i;
      }
    }
  }
  input += best;
  return best > 0;
}

const char *parseInto(const char *input, const char *pattern, struct tm &fields, const Names &names,
                      Read &read, int depth) {
  if (depth >= kDepthLimit) {
    return nullptr;
  }
  auto nested = [&](const char *format) {
    return parseInto(input, format, fields, names, read, depth + 1);
  };
  while (*pattern) {
    if (space(*pattern)) {
      skipSpace(input);
      ++pattern;
      continue;
    }
    if (*pattern != '%') {
      if (*input++ != *pattern++) {
        return nullptr;
      }
      continue;
    }
    ++pattern;
    // Flags and widths mean nothing here; glibc reads them and goes on.
    while (*pattern && strchr("_-0^#+", *pattern)) {
      ++pattern;
    }
    while (*pattern >= '0' && *pattern <= '9') {
      ++pattern;
    }
    if (*pattern == 'E' || *pattern == 'O') {
      ++pattern;
    }
    int64_t value = 0;
    int index = 0;
    char conversion = *pattern++;
    switch (conversion) {
    case '%':
      if (*input++ != '%') {
        return nullptr;
      }
      break;
    case 'n':
    case 't':
      skipSpace(input);
      break;
    case 'a':
    case 'A':
      if (!readName(input, names.days, names.abbreviatedDays, 7, index)) {
        return nullptr;
      }
      fields.tm_wday = index;
      read.weekDay = true;
      break;
    case 'b':
    case 'B':
    case 'h':
      if (!readName(input, names.months, names.abbreviatedMonths, 12, index)) {
        return nullptr;
      }
      fields.tm_mon = index;
      read.month = read.date = true;
      break;
    case 'c':
      input = nested(names.dateTime);
      read.date = true;
      break;
    case 'C':
      if (!readNumber(input, 2, 0, 99, value)) {
        return nullptr;
      }
      read.century = read.date = true;
      read.centuryValue = static_cast<int>(value);
      break;
    case 'd':
    case 'e':
      if (!readNumber(input, 2, 1, 31, value)) {
        return nullptr;
      }
      fields.tm_mday = static_cast<int>(value);
      read.monthDay = read.date = true;
      break;
    case 'D':
      input = nested("%m/%d/%y");
      break;
    case 'F':
      input = nested("%Y-%m-%d");
      break;
    case 'g':
      if (!readNumber(input, 2, 0, 99, value)) {
        return nullptr;
      }
      break;
    case 'G':
      if (!readNumber(input, 4, -9999, 9999, value, true)) {
        return nullptr;
      }
      break;
    case 'H':
    case 'k':
      if (!readNumber(input, 2, 0, 23, value)) {
        return nullptr;
      }
      fields.tm_hour = static_cast<int>(value);
      read.hour12 = false;
      break;
    case 'I':
    case 'l':
      if (!readNumber(input, 2, 1, 12, value)) {
        return nullptr;
      }
      fields.tm_hour = static_cast<int>(value % 12);
      read.hour12 = true;
      break;
    case 'j':
      if (!readNumber(input, 3, 1, 366, value)) {
        return nullptr;
      }
      fields.tm_yday = static_cast<int>(value - 1);
      read.yearDay = read.date = true;
      break;
    case 'm':
      if (!readNumber(input, 2, 1, 12, value)) {
        return nullptr;
      }
      fields.tm_mon = static_cast<int>(value - 1);
      read.month = read.date = true;
      break;
    case 'M':
      if (!readNumber(input, 2, 0, 59, value)) {
        return nullptr;
      }
      fields.tm_min = static_cast<int>(value);
      break;
    case 'p':
    case 'P': {
      skipSpace(input);
      auto am = matches(input, names.am);
      auto pm = matches(input, names.pm);
      if (!am && !pm) {
        return nullptr;
      }
      read.pm = pm > am;
      input += read.pm ? pm : am;
      break;
    }
    case 'r':
      input = nested(orDefault(names.time12, "%I:%M:%S %p"));
      break;
    case 'R':
      input = nested("%H:%M");
      break;
    case 's': {
      if (!readNumber(input, 18, INT64_MIN, INT64_MAX, value, true)) {
        return nullptr;
      }
      auto instant = static_cast<time_t>(value);
      if (!localtime_r(&instant, &fields)) {
        return nullptr;
      }
      read.weekDay = read.yearDay = read.month = read.monthDay = read.year = true;
      read.hour12 = read.century = read.shortYear = false;
      break;
    }
    case 'S':
      if (!readNumber(input, 2, 0, 61, value)) {
        return nullptr;
      }
      fields.tm_sec = static_cast<int>(value);
      break;
    case 'T':
      input = nested("%H:%M:%S");
      break;
    case 'u':
      if (!readNumber(input, 1, 1, 7, value)) {
        return nullptr;
      }
      fields.tm_wday = static_cast<int>(value % 7);
      read.weekDay = true;
      break;
    case 'U':
    case 'W':
      if (!readNumber(input, 2, 0, 53, value)) {
        return nullptr;
      }
      read.week = static_cast<int>(value);
      read.sundayWeek = conversion == 'U';
      read.mondayWeek = conversion == 'W';
      break;
    case 'V':
      if (!readNumber(input, 2, 0, 53, value)) {
        return nullptr;
      }
      break;
    case 'w':
      if (!readNumber(input, 1, 0, 6, value)) {
        return nullptr;
      }
      fields.tm_wday = static_cast<int>(value);
      read.weekDay = true;
      break;
    case 'x':
      input = nested(names.date);
      break;
    case 'X':
      input = nested(names.time);
      break;
    case 'y':
      if (!readNumber(input, 2, 0, 99, value)) {
        return nullptr;
      }
      read.shortYear = read.date = true;
      read.shortYearValue = static_cast<int>(value);
      break;
    case 'Y':
      if (!readNumber(input, 4, -9999, 9999, value, true)) {
        return nullptr;
      }
      fields.tm_year = static_cast<int>(value - 1900);
      read.year = read.date = true;
      read.century = read.shortYear = false;
      break;
    case 'z': {
      skipSpace(input);
      if (*input == 'Z') {
        ++input;
        fields.tm_gmtoff = 0;
        break;
      }
      if (*input != '+' && *input != '-') {
        return nullptr;
      }
      bool negative = *input++ == '-';
      int digits[4];
      int count = 0;
      while (count < 4 && *input >= '0' && *input <= '9') {
        digits[count++] = *input++ - '0';
        if (count == 2 && *input == ':') {
          ++input;
        }
      }
      if (count != 2 && count != 4) {
        return nullptr;
      }
      int hours = digits[0] * 10 + digits[1];
      int minutes = count == 4 ? digits[2] * 10 + digits[3] : 0;
      if (hours > 24 || minutes > 59) {
        return nullptr;
      }
      long offset = hours * 3600L + minutes * 60L;
      fields.tm_gmtoff = negative ? -offset : offset;
      break;
    }
    case 'Z':
      // Read and passed over, as glibc does: an abbreviation does not name one offset.
      skipSpace(input);
      while (*input && !space(*input)) {
        ++input;
      }
      break;
    default:
      return nullptr;
    }
    if (!input) {
      return nullptr;
    }
  }
  return input;
}

constexpr int kMonthStarts[2][13] = {
    {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365},
    {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366},
};

int weekDayOf(int64_t year, int month, int day) {
  auto days = zone::daysFromCivil(year, month + 1, day);
  return static_cast<int>(zone::floorModulo(days + 4, 7));
}

// What the fields read imply about the rest, as glibc works them out.
void finish(struct tm &fields, const Read &read) {
  if (read.hour12 && read.pm) {
    fields.tm_hour += 12;
  }
  if (read.century) {
    fields.tm_year = read.centuryValue * 100 + (read.shortYear ? read.shortYearValue : 0) - 1900;
  } else if (read.shortYear) {
    fields.tm_year = read.shortYearValue + (read.shortYearValue < 69 ? 100 : 0);
  }
  int64_t year = fullYear(fields);
  int leap = zone::leapYear(year) ? 1 : 0;
  if (read.date && !read.weekDay) {
    if (!(read.month && read.monthDay) && read.yearDay) {
      int month = 0;
      while (month < 11 && kMonthStarts[leap][month + 1] <= fields.tm_yday) {
        ++month;
      }
      if (!read.month) {
        fields.tm_mon = month;
      }
      if (!read.monthDay) {
        fields.tm_mday = fields.tm_yday - kMonthStarts[leap][month] + 1;
      }
    }
    if (fields.tm_mon >= 0 && fields.tm_mon < 12) {
      fields.tm_wday = weekDayOf(year, fields.tm_mon, fields.tm_mday);
    }
  }
  if (read.date && !read.yearDay && fields.tm_mon >= 0 && fields.tm_mon < 12) {
    fields.tm_yday = kMonthStarts[leap][fields.tm_mon] + fields.tm_mday - 1;
  }
  if ((read.sundayWeek || read.mondayWeek) && read.weekDay) {
    int offset = read.sundayWeek ? 0 : 1;
    int first = weekDayOf(year, 0, 1);
    if (!read.yearDay) {
      fields.tm_yday =
          (7 - (first - offset)) % 7 + (read.week - 1) * 7 + (fields.tm_wday - offset + 7) % 7;
    }
    if (!read.monthDay || !read.month) {
      int month = 0;
      while (month < 11 && kMonthStarts[leap][month + 1] <= fields.tm_yday) {
        ++month;
      }
      if (!read.month) {
        fields.tm_mon = month;
      }
      if (!read.monthDay) {
        fields.tm_mday = fields.tm_yday - kMonthStarts[leap][month] + 1;
      }
    }
  }
}

} // namespace

size_t format(char *into, size_t size, const char *pattern, const struct tm &fields,
              const Names &names) {
  if (!size) {
    return 0;
  }
  Writer out(into, size);
  formatInto(out, pattern, fields, names, 0);
  if (out.overflowed()) {
    return 0;
  }
  into[out.written()] = '\0';
  return out.written();
}

char *parse(const char *input, const char *pattern, struct tm &fields, const Names &names) {
  Read read;
  const char *end = parseInto(input, pattern, fields, names, read, 0);
  if (!end) {
    return nullptr;
  }
  finish(fields, read);
  return const_cast<char *>(end);
}

} // namespace desktop::base::timeformat
