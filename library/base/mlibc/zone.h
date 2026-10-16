/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Time zone rules
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// What a time zone says about any instant: the rules from a TZif file (RFC 8536) or a POSIX TZ
// string, and the conversions localtime() and mktime() make with them. time.cpp chooses the rules
// and holds the C library's lock around every call here; see services/time.md.
//
// Uses nothing but the C library's allocator and string functions, so the build machine compiles
// it too and checks it against its own C library over every zone (zone_test.cpp).
namespace desktop::base::zone {

// Floor division and its remainder, which has the divisor's sign.
int64_t floorDivide(int64_t value, int64_t by);
int64_t floorModulo(int64_t value, int64_t by);

bool leapYear(int64_t year);

// Days since the epoch of a proleptic Gregorian date, with months and days from 1, and back.
int64_t daysFromCivil(int64_t year, unsigned month, unsigned day);
void civilFromDays(int64_t days, int64_t &year, unsigned &month, unsigned &day);

// One kind of local time: its offset from UTC, whether it is daylight saving time, and its
// abbreviation, such as PDT.
struct Type {
  // Seconds east of UTC.
  int32_t offset = 0;
  bool daylight = false;

  // Kept for as long as the process runs, however often the rules change, since a struct tm's
  // tm_zone points at it.
  const char *abbreviation = "UTC";
};

// A POSIX TZ rule's date: Jn, the nth day of the year from 1 not counting February 29; n, from 0
// counting it; or Mm.w.d, day d (0 is Sunday) of week w (5 is the last) of month m. `time` is the
// seconds past local midnight it takes effect, which may be negative or beyond a day.
struct Date {
  enum class Kind : uint8_t { kJulian, kDay, kMonth };
  Kind kind = Kind::kMonth;
  uint8_t month = 0;
  uint8_t week = 0;
  uint16_t day = 0;
  int32_t time = 7200;
};

// What a POSIX TZ string says: standard time, and daylight saving time between two dates each year.
struct Posix {
  Type standard;
  Type daylight;
  bool hasDaylight = false;
  Date start;
  Date end;
};

// Parses a whole POSIX TZ string, such as "UTC0", "EST5EDT,M3.2.0,M11.1.0" or "<+0330>-3:30". A
// daylight name with no dates takes the United States' rules, as glibc and mlibc do. False, with
// `into` unchanged, if any of it does not parse.
bool parsePosix(const char *text, size_t length, Posix &into);

// The local time `instant` (seconds since the epoch) falls in under `rules`.
Type typeAt(const Posix &rules, int64_t instant);

class Rules {
public:
  Rules() = default;
  ~Rules();
  Rules(const Rules &) = delete;
  Rules &operator=(const Rules &) = delete;

  // Replaces the rules with a TZif file's. False, with the rules unchanged, if it is malformed. A
  // footer that does not parse is ignored, so the last transition's type lasts forever.
  bool loadTzif(const uint8_t *data, size_t size);

  // Replaces the rules with a POSIX TZ string's. False, with the rules unchanged, if it does not
  // parse.
  bool loadPosix(const char *text);

  // UTC, with no transitions.
  void reset();

  // The local time `instant` falls in.
  Type at(int64_t instant) const;

  // The instant a local wall-clock reading `local` (its fields counted as if it were UTC) names,
  // as mktime() chooses it. `daylight` is tm_isdst: negative for no preference.
  //
  // A reading that happens twice, as clocks go back, is the earlier unless `daylight` asks for the
  // later. A reading in a gap, as clocks go forward, is taken in the time before the gap, so
  // 02:30 becomes 03:30, unless `daylight` names the other. A reading `daylight` contradicts, such
  // as noon in July with tm_isdst 0, is taken in the nearest time it does describe, so it moves by
  // the difference, as in glibc and musl.
  int64_t fromLocal(int64_t local, int daylight) const;

  // What tzset() reports: standard time and daylight saving time as the rules now stand, which
  // are the footer's for a file that has one. `daylight` is meaningful only when hasDaylight().
  Type standard() const;
  Type daylight() const;
  bool hasDaylight() const;

private:
  // The transition list's index for `instant`: the last transition at or before it, or -1 before
  // the first.
  int64_t indexAt(int64_t instant) const;

  // The offset of the nearest local time to `instant` that is or is not daylight saving time.
  // False if the rules have none.
  bool nearest(int64_t instant, bool daylight, int32_t &offset) const;

  // Transitions, ascending, and the type each begins.
  int64_t *times_ = nullptr;
  uint8_t *indices_ = nullptr;
  size_t count_ = 0;

  Type *types_ = nullptr;
  size_t typeCount_ = 0;

  // Where the transitions end, if the file says.
  bool hasFooter_ = false;
  Posix footer_;

  // Holds times_, indices_ and types_.
  void *storage_ = nullptr;
};

// An abbreviation kept for the life of the process: the same pointer for the same text.
const char *intern(const char *text, size_t length);
} // namespace desktop::base::zone
