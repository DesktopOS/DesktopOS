/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Time zone rules
 *   Desktop Base Library
 **********************************************************/
#include "zone.h"

#include <stdlib.h>
#include <string.h>

namespace desktop::base::zone {
int64_t floorDivide(int64_t value, int64_t by) {
  return value / by - ((value % by != 0) && ((value < 0) != (by < 0)));
}

int64_t floorModulo(int64_t value, int64_t by) { return value - floorDivide(value, by) * by; }

bool leapYear(int64_t year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }

// Howard Hinnant's days_from_civil and civil_from_days, over 64-bit years.
int64_t daysFromCivil(int64_t year, unsigned month, unsigned day) {
  year -= month <= 2;
  int64_t era = floorDivide(year, 400);
  auto yearOfEra = static_cast<unsigned>(year - era * 400);
  unsigned dayOfYear = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  return era * 146097 + static_cast<int64_t>(dayOfEra) - 719468;
}

void civilFromDays(int64_t days, int64_t &year, unsigned &month, unsigned &day) {
  days += 719468;
  int64_t era = floorDivide(days, 146097);
  auto dayOfEra = static_cast<unsigned>(days - era * 146097);
  unsigned yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
  unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
  unsigned shifted = (5 * dayOfYear + 2) / 153;
  day = dayOfYear - (153 * shifted + 2) / 5 + 1;
  month = shifted < 10 ? shifted + 3 : shifted - 9;
  year = static_cast<int64_t>(yearOfEra) + era * 400 + (month <= 2);
}

namespace {
constexpr int64_t kDay = 86400;

// Offsets beyond these are refused, which keeps the arithmetic below far from overflow. RFC 8536
// recommends [-89999, 93599].
constexpr int32_t kOffsetLimit = 26 * 3600;

// A TZif header is 44 bytes, and counts larger than this are not a time zone.
constexpr size_t kHeaderSize = 44;
constexpr uint32_t kCountLimit = 1 << 20;

int64_t yearOfDay(int64_t days) {
  int64_t year = 0;
  unsigned month = 0;
  unsigned day = 0;
  civilFromDays(days, year, month, day);
  return year;
}

// The day since the epoch a rule's date falls on in `year`.
int64_t dayOf(const Date &date, int64_t year) {
  auto first = daysFromCivil(year, 1, 1);
  switch (date.kind) {
  case Date::Kind::kJulian:
    return first + date.day - 1 + (leapYear(year) && date.day >= 60);
  case Date::Kind::kDay:
    return first + date.day;
  case Date::Kind::kMonth:
    break;
  }

  auto start = daysFromCivil(year, date.month, 1);
  auto next =
      (date.month == 12) ? daysFromCivil(year + 1, 1, 1) : daysFromCivil(year, date.month + 1u, 1);

  // The epoch was a Thursday.
  auto weekday = floorModulo(start + 4, 7);
  auto day = start + (date.day - weekday + 7) % 7 + (date.week - 1) * 7;
  while (day >= next) {
    day -= 7;
  }
  return day;
}

uint32_t big32(const uint8_t *at) {
  return (uint32_t(at[0]) << 24) | (uint32_t(at[1]) << 16) | (uint32_t(at[2]) << 8) | at[3];
}

int64_t big64(const uint8_t *at) {
  return static_cast<int64_t>((uint64_t(big32(at)) << 32) | big32(at + 4));
}

// The POSIX TZ string grammar, over [at, end).
class Parser {
public:
  Parser(const char *text, size_t length) : at_(text), end_(text + length) {}

  bool done() const { return at_ == end_; }

  bool take(char wanted) {
    if (!done() && *at_ == wanted) {
      ++at_;
      return true;
    }
    return false;
  }

  bool digit() const { return !done() && *at_ >= '0' && *at_ <= '9'; }

  // An abbreviation: three or more letters, or anything of letters, digits, + and - in angle
  // brackets.
  bool name(Type &type) {
    const char *start = at_;
    if (take('<')) {
      start = at_;
      while (!done() && *at_ != '>') {
        char c = *at_;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '-')) {
          return false;
        }
        ++at_;
      }
      auto length = static_cast<size_t>(at_ - start);
      if (!take('>') || length == 0) {
        return false;
      }
      type.abbreviation = intern(start, length);
      return true;
    }

    while (!done() && ((*at_ >= 'A' && *at_ <= 'Z') || (*at_ >= 'a' && *at_ <= 'z'))) {
      ++at_;
    }
    auto length = static_cast<size_t>(at_ - start);
    if (length < 3) {
      return false;
    }
    type.abbreviation = intern(start, length);
    return true;
  }

  bool number(int limit, int &value) {
    if (!digit()) {
      return false;
    }
    value = 0;
    while (digit()) {
      value = value * 10 + (*at_++ - '0');
      if (value > limit) {
        return false;
      }
    }
    return true;
  }

  // [+-]hh[:mm[:ss]], in seconds, with hours up to `hours`.
  bool clock(int hours, int32_t &seconds) {
    int sign = take('-') ? -1 : (take('+'), 1);
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!number(hours, hour)) {
      return false;
    }
    if (take(':')) {
      if (!number(59, minute)) {
        return false;
      }
      if (take(':') && !number(59, second)) {
        return false;
      }
    }
    seconds = sign * (hour * 3600 + minute * 60 + second);
    return true;
  }

  // Jn, n or Mm.w.d, then an optional /time.
  bool date(Date &into) {
    int value = 0;
    if (take('J')) {
      if (!number(365, value) || value < 1) {
        return false;
      }
      into.kind = Date::Kind::kJulian;
      into.day = static_cast<uint16_t>(value);
    } else if (take('M')) {
      int week = 0;
      int day = 0;
      if (!number(12, value) || value < 1 || !take('.') || !number(5, week) || week < 1 ||
          !take('.') || !number(6, day)) {
        return false;
      }
      into.kind = Date::Kind::kMonth;
      into.month = static_cast<uint8_t>(value);
      into.week = static_cast<uint8_t>(week);
      into.day = static_cast<uint16_t>(day);
    } else {
      if (!number(365, value)) {
        return false;
      }
      into.kind = Date::Kind::kDay;
      into.day = static_cast<uint16_t>(value);
    }

    into.time = 7200;
    // RFC 8536 extends the hours to 167, which permanent daylight saving time needs.
    return !take('/') || clock(167, into.time);
  }

private:
  const char *at_;
  const char *end_;
};
} // namespace

const char *intern(const char *text, size_t length) {
  struct Interned {
    Interned *next;
    char text[1];
  };
  static Interned *interned = nullptr;

  for (auto *entry = interned; entry; entry = entry->next) {
    if (!strncmp(entry->text, text, length) && !entry->text[length]) {
      return entry->text;
    }
  }

  auto *entry = static_cast<Interned *>(malloc(sizeof(Interned) + length));
  if (!entry) {
    return "";
  }
  memcpy(entry->text, text, length);
  entry->text[length] = '\0';
  entry->next = interned;
  interned = entry;
  return entry->text;
}

bool parsePosix(const char *text, size_t length, Posix &into) {
  Parser parser(text, length);
  Posix rules;
  int32_t west = 0;
  if (!parser.name(rules.standard) || !parser.clock(24, west)) {
    return false;
  }
  rules.standard.offset = -west;

  if (!parser.done()) {
    rules.hasDaylight = true;
    rules.daylight.daylight = true;
    if (!parser.name(rules.daylight)) {
      return false;
    }
    rules.daylight.offset = rules.standard.offset + 3600;
    if (!parser.done() && !parser.take(',')) {
      if (!parser.clock(24, west)) {
        return false;
      }
      rules.daylight.offset = -west;
      if (!parser.done() && !parser.take(',')) {
        return false;
      }
    }

    if (parser.done()) {
      // The United States' rules since 2007, which glibc and mlibc assume too.
      rules.start = {Date::Kind::kMonth, 3, 2, 0, 7200};
      rules.end = {Date::Kind::kMonth, 11, 1, 0, 7200};
    } else if (!parser.date(rules.start) || !parser.take(',') || !parser.date(rules.end)) {
      return false;
    }
  }

  if (!parser.done()) {
    return false;
  }
  into = rules;
  return true;
}

Type typeAt(const Posix &rules, int64_t instant) {
  if (!rules.hasDaylight) {
    return rules.standard;
  }

  // The rules' dates are in the year standard time says it is.
  auto year = yearOfDay(floorDivide(instant + rules.standard.offset, kDay));
  auto start = dayOf(rules.start, year) * kDay + rules.start.time - rules.standard.offset;
  auto end = dayOf(rules.end, year) * kDay + rules.end.time - rules.daylight.offset;

  // Northern rules start before they end within a year; southern ones end first.
  bool daylight =
      (start < end) ? (instant >= start && instant < end) : !(instant >= end && instant < start);
  return daylight ? rules.daylight : rules.standard;
}

Rules::~Rules() { free(storage_); }

void Rules::reset() {
  free(storage_);
  storage_ = nullptr;
  times_ = nullptr;
  indices_ = nullptr;
  types_ = nullptr;
  count_ = 0;
  typeCount_ = 0;
  hasFooter_ = false;
  footer_ = Posix();
}

bool Rules::loadPosix(const char *text) {
  Posix parsed;
  if (!parsePosix(text, strlen(text), parsed)) {
    return false;
  }
  reset();
  hasFooter_ = true;
  footer_ = parsed;
  return true;
}

bool Rules::loadTzif(const uint8_t *data, size_t size) {
  struct Header {
    uint8_t version;
    size_t utCount, standardCount, leapCount, timeCount, typeCount, characterCount;
  };
  auto header = [](const uint8_t *at, size_t left, Header &into) {
    if (left < kHeaderSize || memcmp(at, "TZif", 4)) {
      return false;
    }
    into.version = at[4];
    into.utCount = big32(at + 20);
    into.standardCount = big32(at + 24);
    into.leapCount = big32(at + 28);
    into.timeCount = big32(at + 32);
    into.typeCount = big32(at + 36);
    into.characterCount = big32(at + 40);
    return into.utCount < kCountLimit && into.standardCount < kCountLimit &&
           into.leapCount < kCountLimit && into.timeCount < kCountLimit &&
           into.typeCount < kCountLimit && into.characterCount < kCountLimit;
  };
  auto blockSize = [](const Header &header, size_t timeSize) {
    return header.timeCount * (timeSize + 1) + header.typeCount * 6 + header.characterCount +
           header.leapCount * (timeSize + 4) + header.standardCount + header.utCount;
  };

  // Version 2 and later repeat the data with 64-bit times after the version 1 block, and end with
  // a footer; only that second half is read. Version 1 files have only 32-bit times.
  Header first;
  if (!header(data, size, first)) {
    return false;
  }
  size_t offset = kHeaderSize + blockSize(first, 4);
  if (offset > size) {
    return false;
  }

  Header used = first;
  size_t timeSize = 4;
  const uint8_t *block = data + kHeaderSize;
  if (first.version >= '2') {
    if (!header(data + offset, size - offset, used)) {
      return false;
    }
    block = data + offset + kHeaderSize;
    offset += kHeaderSize + blockSize(used, 8);
    if (offset > size) {
      return false;
    }
    timeSize = 8;
  }

  if (used.typeCount == 0 || used.typeCount > 256 || used.characterCount == 0 ||
      (used.utCount && used.utCount != used.typeCount) ||
      (used.standardCount && used.standardCount != used.typeCount)) {
    return false;
  }

  const uint8_t *times = block;
  const uint8_t *indices = times + used.timeCount * timeSize;
  const uint8_t *types = indices + used.timeCount;
  const auto *characters = reinterpret_cast<const char *>(types + used.typeCount * 6);

  Posix footer;
  bool hasFooter = false;
  if (timeSize == 8) {
    // A newline, the TZ string, and a newline. An empty string says nothing; one that does not
    // parse is ignored rather than refusing what the transitions say.
    const auto *text = reinterpret_cast<const char *>(data + offset);
    size_t left = size - offset;
    if (left >= 2 && text[0] == '\n') {
      const auto *close = static_cast<const char *>(memchr(text + 1, '\n', left - 1));
      if (close && close > text + 1) {
        hasFooter = parsePosix(text + 1, static_cast<size_t>(close - text - 1), footer);
      }
    }
  }

  size_t bytes = used.timeCount * sizeof(int64_t) + used.typeCount * sizeof(Type) + used.timeCount;
  auto *storage = static_cast<uint8_t *>(malloc(bytes ? bytes : 1));
  if (!storage) {
    return false;
  }
  auto *newTimes = reinterpret_cast<int64_t *>(storage);
  auto *newTypes = reinterpret_cast<Type *>(storage + used.timeCount * sizeof(int64_t));
  auto *newIndices = reinterpret_cast<uint8_t *>(newTypes + used.typeCount);

  for (size_t index = 0; index < used.typeCount; ++index) {
    const uint8_t *at = types + index * 6;
    auto utOffset = static_cast<int32_t>(big32(at));
    uint8_t abbreviation = at[5];
    if (utOffset <= -kOffsetLimit || utOffset >= kOffsetLimit || at[4] > 1 ||
        abbreviation >= used.characterCount) {
      free(storage);
      return false;
    }
    const auto *name = characters + abbreviation;
    const auto *terminator =
        static_cast<const char *>(memchr(name, '\0', used.characterCount - abbreviation));
    if (!terminator) {
      free(storage);
      return false;
    }
    newTypes[index] = {utOffset, at[4] == 1, intern(name, static_cast<size_t>(terminator - name))};
  }

  for (size_t index = 0; index < used.timeCount; ++index) {
    newTimes[index] =
        (timeSize == 8) ? big64(times + index * 8) : static_cast<int32_t>(big32(times + index * 4));
    newIndices[index] = indices[index];
    if (newIndices[index] >= used.typeCount || (index && newTimes[index] <= newTimes[index - 1])) {
      free(storage);
      return false;
    }
  }

  reset();
  storage_ = storage;
  times_ = newTimes;
  indices_ = newIndices;
  count_ = used.timeCount;
  types_ = newTypes;
  typeCount_ = used.typeCount;
  hasFooter_ = hasFooter;
  footer_ = footer;
  return true;
}

int64_t Rules::indexAt(int64_t instant) const {
  // The first transition after the instant, then the one before it.
  size_t low = 0;
  size_t high = count_;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (times_[middle] <= instant) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return static_cast<int64_t>(low) - 1;
}

Type Rules::at(int64_t instant) const {
  // The footer covers everything from the last transition on, and everything when there are none.
  if (hasFooter_ && (count_ == 0 || instant >= times_[count_ - 1])) {
    return typeAt(footer_, instant);
  }
  if (typeCount_ == 0) {
    return Type();
  }

  // Before the first transition, the first type: RFC 8536 section 3.2.
  auto index = indexAt(instant);
  return types_[index < 0 ? 0 : indices_[index]];
}

bool Rules::nearest(int64_t instant, bool daylight, int32_t &offset) const {
  auto here = at(instant);
  if (here.daylight == daylight) {
    offset = here.offset;
    return true;
  }
  if (hasFooter_ && footer_.hasDaylight && (count_ == 0 || instant >= times_[count_ - 1])) {
    offset = daylight ? footer_.daylight.offset : footer_.standard.offset;
    return true;
  }

  // Outward through the transitions, earlier first at each distance.
  auto index = indexAt(instant);
  auto typeOf = [&](int64_t at) { return types_[at < 0 ? 0 : indices_[at]]; };
  for (int64_t distance = 1; distance <= static_cast<int64_t>(count_); ++distance) {
    if (index - distance >= -1 && typeOf(index - distance).daylight == daylight) {
      offset = typeOf(index - distance).offset;
      return true;
    }
    if (index + distance < static_cast<int64_t>(count_) &&
        typeOf(index + distance).daylight == daylight) {
      offset = typeOf(index + distance).offset;
      return true;
    }
  }
  return false;
}

int64_t Rules::fromLocal(int64_t local, int daylight) const {
  // Every offset the rules use. An instant `local - offset` that the rules give that offset is a
  // reading of `local`; there are two where clocks go back, and none where they go forward.
  int32_t offsets[258];
  size_t offsetCount = 0;
  auto add = [&](int32_t offset) {
    for (size_t index = 0; index < offsetCount; ++index) {
      if (offsets[index] == offset) {
        return;
      }
    }
    offsets[offsetCount++] = offset;
  };
  for (size_t index = 0; index < typeCount_; ++index) {
    add(types_[index].offset);
  }
  if (hasFooter_) {
    add(footer_.standard.offset);
    if (footer_.hasDaylight) {
      add(footer_.daylight.offset);
    }
  }
  if (offsetCount == 0) {
    add(0);
  }

  bool found = false;
  int64_t earliest = 0;
  bool matched = false;
  int64_t earliestMatching = 0;
  int32_t minimum = offsets[0];
  for (size_t index = 0; index < offsetCount; ++index) {
    auto offset = offsets[index];
    if (offset < minimum) {
      minimum = offset;
    }
    auto instant = local - offset;
    auto type = at(instant);
    if (type.offset != offset) {
      continue;
    }
    if (!found || instant < earliest) {
      earliest = instant;
      found = true;
    }
    if (daylight >= 0 && type.daylight == (daylight > 0) &&
        (!matched || instant < earliestMatching)) {
      earliestMatching = instant;
      matched = true;
    }
  }

  if (matched) {
    return earliestMatching;
  }

  // In a gap, the time before it: the offset after the gap, at the latest instant the reading
  // could be, and then the offset in effect before that offset's reading.
  auto reading = earliest;
  if (!found) {
    auto after = at(local - minimum).offset;
    reading = local - at(local - after).offset;
  }

  int32_t other = 0;
  if (daylight >= 0 && nearest(reading, daylight > 0, other)) {
    return local - other;
  }
  return reading;
}

Type Rules::standard() const {
  if (hasFooter_) {
    return footer_.standard;
  }
  for (auto index = static_cast<int64_t>(count_) - 1; index >= 0; --index) {
    if (!types_[indices_[index]].daylight) {
      return types_[indices_[index]];
    }
  }
  return typeCount_ ? types_[0] : Type();
}

Type Rules::daylight() const {
  if (hasFooter_) {
    return footer_.hasDaylight ? footer_.daylight : footer_.standard;
  }
  for (auto index = static_cast<int64_t>(count_) - 1; index >= 0; --index) {
    if (types_[indices_[index]].daylight) {
      return types_[indices_[index]];
    }
  }
  return standard();
}

bool Rules::hasDaylight() const {
  if (hasFooter_) {
    return footer_.hasDaylight;
  }
  for (size_t index = 0; index < count_; ++index) {
    if (types_[indices_[index]].daylight) {
      return true;
    }
  }
  return false;
}
} // namespace desktop::base::zone
