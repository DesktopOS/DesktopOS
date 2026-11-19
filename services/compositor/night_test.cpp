/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Night light schedule tests
 *   Desktop Compositor
 **********************************************************/
#include <cstdio>
#include <ctime>
#include <display/color.h>

#include "night.h"

using namespace desktop::compositor::night;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// Days since the epoch to the day of the year, from 1, by the C library's UTC calendar.
int dayOfYear(int64_t day) {
  time_t seconds = static_cast<time_t>(day * 86400);
  tm calendar{};
  gmtime_r(&seconds, &calendar);
  return calendar.tm_yday + 1;
}

// Seconds since the epoch of a UTC date and time.
int64_t utc(int year, int month, int day, int hour, int minute) {
  tm calendar{};
  calendar.tm_year = year - 1900;
  calendar.tm_mon = month - 1;
  calendar.tm_mday = day;
  calendar.tm_hour = hour;
  calendar.tm_min = minute;
  return static_cast<int64_t>(timegm(&calendar));
}

bool within(int64_t value, int64_t expected, int64_t seconds) {
  return (value >= expected - seconds) && (value <= expected + seconds);
}
} // namespace

int main() {
  check("09:05 is 545 minutes", minutesOf("09:05") == 545);
  check("23:59 is the last minute", minutesOf("23:59") == 1439);
  check("24:00 is no time", !minutesOf("24:00"));
  check("9:05 is no time", !minutesOf("9:05"));
  check("12:60 is no time", !minutesOf("12:60"));

  // zone1970.tab's lines for New York (degrees and minutes) and Tromsø's Arctic zone (with
  // seconds).
  constexpr std::string_view kTable =
      "# tz zone descriptions\n"
      "US\t+404251-0740023\tAmerica/New_York\tEastern (most areas)\n"
      "GB,GG,IM,JE\t+513030-0000731\tEurope/London\n"
      "NO,SJ\t+5955+01045\tEurope/Oslo\n";
  auto newYork = placeOf(kTable, "America/New_York");
  check("New York is at 40.71 N, 74.01 W",
        newYork && (newYork->latitude > 40.714) && (newYork->latitude < 40.715) &&
            (newYork->longitude < -74.006) && (newYork->longitude > -74.007));
  auto oslo = placeOf(kTable, "Europe/Oslo");
  check("Oslo is at 59.92 N, 10.75 E", oslo && (oslo->latitude > 59.91) &&
                                           (oslo->latitude < 59.92) && (oslo->longitude > 10.74) &&
                                           (oslo->longitude < 10.76));
  check("UTC has no place", !placeOf(kTable, "UTC"));

  // New York at the June solstice of 2026: sunrise about 5:25 and sunset about 20:31, Eastern
  // daylight time (UTC-4), as NOAA's calculator gives them; within three minutes.
  auto june = utc(2026, 6, 21, 12, 0) / 86400;
  auto summer = sunOn(june, dayOfYear(june), *newYork);
  check("New York's sun rises and sets in June", summer.kind == Sun::Kind::kRisesAndSets);
  check("it rises about 09:25 UTC", within(summer.rise, utc(2026, 6, 21, 9, 25), 180));
  check("it sets about 00:31 UTC the next day", within(summer.set, utc(2026, 6, 22, 0, 31), 180));

  // London at the December solstice: about 08:04 and 15:54 GMT.
  auto london = placeOf(kTable, "Europe/London").value();
  auto december = utc(2026, 12, 21, 12, 0) / 86400;
  auto winter = sunOn(december, dayOfYear(december), london);
  check("London's sun rises about 08:04", within(winter.rise, utc(2026, 12, 21, 8, 4), 180));
  check("and sets about 15:54", within(winter.set, utc(2026, 12, 21, 15, 54), 180));

  // Tromsø, 69.65 N: the sun stays down in December and up in June.
  Place tromso{69.65, 18.96};
  check("the sun stays down at Tromsø in December",
        sunOn(december, dayOfYear(december), tromso).kind == Sun::Kind::kAlwaysDown);
  check("and up in June", sunOn(june, dayOfYear(june), tromso).kind == Sun::Kind::kAlwaysUp);

  // Night by the sun in New York: at 23:00 local (03:00 UTC) on June 21 it is night until sunrise;
  // at noon it is day until sunset.
  auto late = bySun(utc(2026, 6, 21, 3, 0), *newYork, dayOfYear);
  check("it is night at 11 pm", late.night);
  check("until sunrise", late.changes && within(*late.changes, utc(2026, 6, 21, 9, 25), 180));
  auto noon = bySun(utc(2026, 6, 21, 16, 0), *newYork, dayOfYear);
  check("it is day at noon", !noon.night);
  check("until sunset", noon.changes && within(*noon.changes, utc(2026, 6, 22, 0, 31), 180));
  auto polar = bySun(utc(2026, 12, 21, 12, 0), tromso, dayOfYear);
  check("it is night at noon in the polar night", polar.night);

  // By the clock: 21:00 to 07:00.
  auto evening = byHours(1000, 22 * 60, 30, 21 * 60, 7 * 60);
  check("22:00 is night", evening.night);
  check("until 07:00, nine hours less thirty seconds on", evening.changes == 1000 + 9 * 3600 - 30);
  auto morning = byHours(1000, 8 * 60, 0, 21 * 60, 7 * 60);
  check("08:00 is day, until 21:00", !morning.night && (morning.changes == 1000 + 13 * 3600));
  auto inside = byHours(1000, 13 * 60, 0, 12 * 60, 14 * 60);
  check("a span within the day is night inside it", inside.night);
  check("equal times are never night", !byHours(1000, 0, 0, 600, 600).night);

  // Gains: ones at 6500 K, warmer below it with red kept whole, and blue dimmed most.
  using namespace desktop::display::color;
  auto neutral = nightGains(kSrgb, kNeutralKelvin);
  check("6500 K changes nothing", (neutral[0] == 1) && (neutral[1] == 1) && (neutral[2] == 1));
  auto warm = nightGains(kSrgb, 3400);
  check("3400 K keeps red and dims blue most",
        (warm[0] == 1) && (warm[1] < 1) && (warm[2] < warm[1]) && (warm[2] > 0.2));
  auto warmer = nightGains(kSrgb, 2000);
  check("2000 K dims more than 3400 K", (warmer[1] < warm[1]) && (warmer[2] < warm[2]));
  auto reddest = nightGains(kSrgb, 1667);
  check("no gain is below zero", (reddest[1] >= 0) && (reddest[2] == 0));
  check("the Planckian locus at 6500 K is near D65", near(planckian(6500), kD65, 0.01));

  if (failures) {
    printf("%d night light check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
