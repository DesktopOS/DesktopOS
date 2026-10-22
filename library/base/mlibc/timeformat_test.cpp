/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Writing and reading times, checked
 *   Desktop Base Library
 **********************************************************/
#include "timeformat.h"

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

// timeformat.cpp on the build machine, against outputs worked out by hand: every conversion and
// flag in the C locale, ISO 8601 weeks at the ends of years, and a locale with names outside ASCII.
// Runs in UTC, which %s and strptime's %s read through the build machine's mktime and localtime.
namespace {
using namespace desktop::base::timeformat;

int failures = 0;

void fail(const std::string &what) {
  ++failures;
  printf("%s\n", what.c_str());
}

struct tm at(int year, int month, int day, int hour, int minute, int second, long offset = 0,
             const char *zone = "UTC") {
  struct tm fields{};
  fields.tm_year = year - 1900;
  fields.tm_mon = month - 1;
  fields.tm_mday = day;
  fields.tm_hour = hour;
  fields.tm_min = minute;
  fields.tm_sec = second;
  time_t instant = timegm(&fields);
  gmtime_r(&instant, &fields);
  fields.tm_gmtoff = offset;
  fields.tm_zone = const_cast<char *>(zone);
  return fields;
}

void expect(const struct tm &fields, const char *pattern, const char *expected,
            const Names &names = kCNames) {
  char text[256];
  size_t length = format(text, sizeof(text), pattern, fields, names);
  if (length != strlen(expected) || strcmp(text, expected) != 0) {
    fail(std::string("format \"") + pattern + "\" gave \"" + (length ? text : "") + "\", not \"" +
         expected + "\"");
  }
}

// Reads `input` with `pattern` into fields that start as zeros, and checks the date and time it
// names and how much it read.
void expectRead(const char *input, const char *pattern, int year, int month, int day, int hour,
                int minute, int second, int weekDay, int yearDay, const char *rest = "",
                const Names &names = kCNames) {
  struct tm fields{};
  const char *end = parse(input, pattern, fields, names);
  char got[160];
  if (!end) {
    fail(std::string("parse \"") + input + "\" with \"" + pattern + "\" failed");
    return;
  }
  snprintf(got, sizeof(got), "%d-%d-%d %d:%d:%d wday %d yday %d rest \"%s\"", fields.tm_year + 1900,
           fields.tm_mon + 1, fields.tm_mday, fields.tm_hour, fields.tm_min, fields.tm_sec,
           fields.tm_wday, fields.tm_yday, end);
  char wanted[160];
  snprintf(wanted, sizeof(wanted), "%d-%d-%d %d:%d:%d wday %d yday %d rest \"%s\"", year, month,
           day, hour, minute, second, weekDay, yearDay, rest);
  if (strcmp(got, wanted) != 0) {
    fail(std::string("parse \"") + input + "\" with \"" + pattern + "\" gave " + got + ", not " +
         wanted);
  }
}

void expectRefused(const char *input, const char *pattern) {
  struct tm fields{};
  if (parse(input, pattern, fields, kCNames)) {
    fail(std::string("parse \"") + input + "\" with \"" + pattern + "\" was accepted");
  }
}

void expectOffset(const char *input, long offset) {
  struct tm fields{};
  if (!parse(input, "%z", fields, kCNames) || fields.tm_gmtoff != offset) {
    fail(std::string("parse \"") + input + "\" with \"%z\" gave " +
         std::to_string(fields.tm_gmtoff) + ", not " + std::to_string(offset));
  }
}

void conversions() {
  // Wednesday 21 October 2026, the year's 294th day, in ISO week 43.
  auto day = at(2026, 10, 21, 15, 4, 5);
  expect(day, "%a %A %b %B %h", "Wed Wednesday Oct October Oct");
  expect(day, "%c", "Wed Oct 21 15:04:05 2026");
  expect(day, "%C %d %D %e %F", "20 21 10/21/26 21 2026-10-21");
  expect(day, "%g %G %V", "26 2026 43");
  expect(day, "%H %I %j %k %l %m %M", "15 03 294 15  3 10 04");
  expect(day, "%n%t%%", "\n\t%");
  expect(day, "%p %P %r %R %S %T", "PM pm 03:04:05 PM 15:04 05 15:04:05");
  expect(day, "%s", "1792595045");
  expect(day, "%u %U %w %W", "3 42 3 42");
  expect(day, "%x %X %y %Y %z %Z", "10/21/26 15:04:05 26 2026 +0000 UTC");
  expect(day, "%Ec %EC %Ex %EX %Ey %EY", "Wed Oct 21 15:04:05 2026 20 10/21/26 15:04:05 26 2026");
  expect(day, "%Od %Oe %OH %OI %Om %OM %OS %Ou %OU %OV %Ow %OW %Oy",
         "21 21 15 03 10 04 05 3 42 43 3 42 26");

  // Monday 5 January 2026, before noon.
  auto morning = at(2026, 1, 5, 9, 7, 0);
  expect(morning, "%-d|%_d|%-I|%-m|%_H|%-j", "5| 5|9|1| 9|5");
  expect(morning, "%^a %^B %#b %#p %^p %#Z", "MON JANUARY JAN am AM utc");
  expect(morning, "%10A|%-10A|%010d|%_5Y|%3e|%04y", "    Monday|Monday|0000000005| 2026|  5|0026");
  expect(morning, "%12D|%^c", "    01/05/26|MON JAN  5 09:07:00 2026");
  expect(morning, "%I %p", "09 AM");
  expect(at(2026, 1, 5, 0, 30, 0), "%I %l %p", "12 12 AM");
  expect(at(2026, 1, 5, 12, 30, 0), "%I %p", "12 PM");

  auto india = at(2026, 1, 5, 9, 7, 0, 19800, "IST");
  expect(india, "%z %:z %::z %Z", "+0530 +05:30 +05:30:00 IST");
  auto newfoundland = at(2026, 1, 5, 9, 7, 0, -(3 * 3600 + 30 * 60), "NST");
  expect(newfoundland, "%z %:z", "-0330 -03:30");

  // What is not a conversion is copied as written.
  expect(day, "%Q %Ed %:a 100%", "%Q %Ed %:a 100%");
  expect(day, "plain text", "plain text");

  // A result that does not fit with its terminator is 0.
  char small[5];
  if (format(small, sizeof(small), "%Y-", day, kCNames) != 0) {
    fail("a result one byte too long was written");
  }
  if (format(small, sizeof(small), "%Y", day, kCNames) != 4) {
    fail("a result that just fits was refused");
  }
}

void isoWeeks() {
  // 2026 begins on a Thursday, so it has 53 weeks and the first days of 2027 are its last.
  expect(at(2027, 1, 1, 0, 0, 0), "%G-W%V-%u", "2026-W53-5");
  expect(at(2027, 1, 4, 0, 0, 0), "%G-W%V-%u", "2027-W01-1");
  expect(at(2024, 12, 30, 0, 0, 0), "%G-W%V-%u %g", "2025-W01-1 25");
  expect(at(2026, 1, 1, 0, 0, 0), "%G-W%V-%u %U %W", "2026-W01-4 00 00");
  expect(at(2021, 1, 3, 0, 0, 0), "%G-W%V-%u %U %W", "2020-W53-7 01 00");
}

void reading() {
  expectRead("2026-10-21 15:04:05", "%Y-%m-%d %H:%M:%S", 2026, 10, 21, 15, 4, 5, 3, 293);
  expectRead("Wed Oct 21 15:04:05 2026", "%c", 2026, 10, 21, 15, 4, 5, 3, 293);
  expectRead("  21 OCTOBER 2026", "%d %B %Y", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("wednesday, oct 21 2026", "%A, %b %d %Y", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("03:04:05 PM", "%r", 1900, 1, 0, 15, 4, 5, 0, 0);
  expectRead("12:00 am", "%I:%M %p", 1900, 1, 0, 0, 0, 0, 0, 0);
  expectRead("12:00 PM", "%I:%M %p", 1900, 1, 0, 12, 0, 0, 0, 0);
  expectRead("10/21/26", "%D", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("1/2/69", "%m/%d/%y", 1969, 1, 2, 0, 0, 0, 4, 1);
  expectRead("1/2/68", "%m/%d/%y", 2068, 1, 2, 0, 0, 0, 1, 1);
  expectRead("2026-10-21", "%C%y-%m-%d", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("294 2026", "%j %Y", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("2026 42 3", "%Y %U %w", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("2026 42 3", "%Y %W %u", 2026, 10, 21, 0, 0, 0, 3, 293);
  expectRead("1792595045", "%s", 2026, 10, 21, 15, 4, 5, 3, 293);
  expectRead("15:04 tail", "%H:%M", 1900, 1, 0, 15, 4, 0, 0, 0, " tail");
  expectRead("PDT rest", "%Z", 1900, 1, 0, 0, 0, 0, 0, 0, " rest");
  expectRead("2026-10-21T15:04:05", "%FT%T", 2026, 10, 21, 15, 4, 5, 3, 293);
  expectRead("7%", "%-d%%", 1900, 1, 7, 0, 0, 0, 0, 6);

  expectOffset("+05:30", 19800);
  expectOffset("-0800", -28800);
  expectOffset("+09", 32400);
  expectOffset("Z", 0);

  expectRefused("2026-13-01", "%Y-%m-%d");
  expectRefused("abc", "%d");
  expectRefused("24:00", "%H:%M");
  expectRefused("Wed", "%B");
  expectRefused("2026-10-21", "%Y/%m/%d");
}

// A locale's own names, outside ASCII, with the day before the month, as fr_FR has them.
const Names kFrench = {
    {"dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam."},
    {"dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"},
    {"janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.",
     "déc."},
    {"janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août", "septembre",
     "octobre", "novembre", "décembre"},
    "",
    "",
    "%a %d %b %Y %T",
    "%d/%m/%Y",
    "%T",
    "",
    "",
    "",
    "",
};

void otherLocale() {
  auto february = at(2026, 2, 21, 15, 4, 5);
  expect(february, "%c", "sam. 21 févr. 2026 15:04:05", kFrench);
  expect(february, "%x %X", "21/02/2026 15:04:05", kFrench);
  expect(february, "%^B %^b %#B", "FÉVRIER FÉVR. FÉVRIER", kFrench);
  expect(february, "%10b|", "     févr.|", kFrench);
  expect(february, "[%p]", "[]", kFrench);
  expectRead("21 février 2026", "%d %B %Y", 2026, 2, 21, 0, 0, 0, 6, 51, "", kFrench);
  expectRead("21 FÉVR. 2026", "%d %b %Y", 2026, 2, 21, 0, 0, 0, 6, 51, "", kFrench);
  expectRead("sam. 21 févr. 2026 15:04:05", "%c", 2026, 2, 21, 15, 4, 5, 6, 51, "", kFrench);
  expectRead("21/02/2026", "%x", 2026, 2, 21, 0, 0, 0, 6, 51, "", kFrench);
}

} // namespace

int main() {
  setenv("TZ", "UTC", 1);
  tzset();
  // The case flags and case-insensitive names ask the C library about characters outside ASCII.
  setlocale(LC_CTYPE, "en_US.UTF-8");
  conversions();
  isoWeeks();
  reading();
  otherLocale();
  if (failures) {
    printf("%d failure(s)\n", failures);
    return 1;
  }
  printf("Time formats are as expected.\n");
  return 0;
}
