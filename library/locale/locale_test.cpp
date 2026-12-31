/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <locale/locale.h>

#include <cstdio>
#include <cstdlib>
#include <string>

// locale.cpp on the build machine, over the data the image installs, which ICU_DATA names: the
// identifiers preferences make, times and dates of each length in a few locales and with each
// change, numbers, collation and capitals. Runs in UTC, as the C library's local time it formats
// in.
namespace {
using namespace desktop::locale;

int failures = 0;

void expect(const char *what, const std::string &got, const char *wanted) {
  if (got != wanted) {
    ++failures;
    printf("%s: \"%s\", not \"%s\"\n", what, got.c_str(), wanted);
  }
}

void expect(const char *what, bool okay) {
  if (!okay) {
    ++failures;
    printf("%s\n", what);
  }
}

// Wednesday 21 October 2026, 15:04:05 UTC.
constexpr time_t kInstant = 1792595045;

Locale with(const char *tag, HourCycle cycle = HourCycle::kAutomatic, int firstDay = -1,
            Measurement measurement = Measurement::kAutomatic) {
  Preferences preferences;
  preferences.tag = tag;
  preferences.hourCycle = cycle;
  preferences.firstDayOfWeek = firstDay;
  preferences.measurement = measurement;
  return Locale(preferences);
}

void identifiers() {
  expect("plain", Preferences{}.identifier(), "en-US");
  Preferences changed;
  changed.tag = "de-DE";
  changed.hourCycle = HourCycle::k12;
  changed.firstDayOfWeek = 0;
  changed.measurement = Measurement::kUnitedStates;
  expect("every change", changed.identifier(), "de-DE-u-fw-sun-hc-h12-ms-ussystem");
}

void times() {
  auto american = with("en-US");
  expect("American short time", american.time(kInstant), "3:04 PM");
  expect("American medium time", american.time(kInstant, Length::kMedium), "3:04:05 PM");
  expect("American short date", american.date(kInstant), "10/21/2026");
  expect("American medium date", american.date(kInstant, Length::kMedium), "Oct 21, 2026");
  expect("American long date", american.date(kInstant, Length::kLong), "October 21, 2026");
  expect("American full date", american.date(kInstant, Length::kFull),
         "Wednesday, October 21, 2026");
  expect("American date and time", american.dateTime(kInstant), "10/21/2026, 3:04 PM");
  expect("an American skeleton", american.format(kInstant, "MMMd"), "Oct 21");
  expect("American clocks are 12-hour", !american.twentyFourHour());
  expect("American weeks begin on Sunday", american.firstDayOfWeek() == 0);
  expect("Americans measure in US units", american.measurement() == Measurement::kUnitedStates);

  auto german = with("de-DE");
  expect("German time", german.time(kInstant), "15:04");
  expect("German date", german.date(kInstant, Length::kFull), "Mittwoch, 21. Oktober 2026");
  expect("German clocks are 24-hour", german.twentyFourHour());
  expect("German weeks begin on Monday", german.firstDayOfWeek() == 1);
  expect("Germans measure in metric", german.measurement() == Measurement::kMetric);

  expect("a British date", with("en-GB").date(kInstant), "21/10/2026");
  expect("a Japanese date", with("ja-JP").date(kInstant, Length::kLong), "2026年10月21日");

  auto changed = with("en-US", HourCycle::k24, 1, Measurement::kMetric);
  expect("a 24-hour American time", changed.time(kInstant), "15:04");
  expect("the change is in effect", changed.twentyFourHour());
  expect("a week beginning on Monday", changed.firstDayOfWeek() == 1);
  expect("metric in America", changed.measurement() == Measurement::kMetric);
  expect("a 12-hour German time", with("de-DE", HourCycle::k12).time(kInstant), "3:04 PM");
}

void numbers() {
  expect("an American number", with("en-US").number(1234567.5), "1,234,567.5");
  expect("a German number", with("de-DE").number(1234567.5), "1.234.567,5");
  expect("fixed fraction digits", with("en-US").number(2.0, 2), "2.00");
  expect("an Indian integer", with("en-IN").integer(1234567), "12,34,567");
}

void collation() {
  auto american = with("en-US");
  expect("case is a lesser difference than letters", american.compare("apple", "Banana") < 0);
  expect("accents are a lesser difference than letters", american.compare("été", "f") < 0);
  expect("equal strings", american.compare("same", "same") == 0);
  expect("digits by digit", american.compare("file10", "file2") < 0);
  expect("digits by value", american.compare("file2", "file10", true) < 0);
  expect("Swedish a with a ring after z", with("sv-SE").compare("z", "år") < 0);
}

void capitals() {
  auto american = with("en-US");
  expect("small letters", american.capitalize("My ÉTÉ.JPG", Capitals::kNone), "my été.jpg");
  expect("capitals", american.capitalize("my été.jpg", Capitals::kAll), "MY ÉTÉ.JPG");
  expect("each word", american.capitalize("DON'T_go 2nd-best été", Capitals::kWords),
         "Don't_Go 2nd-Best Été");
  expect("the first word", american.capitalize("(MY HOLIDAY) photos", Capitals::kFirst),
         "(My holiday) photos");
  expect("a Turkish i", with("tr-TR").capitalize("izmir", Capitals::kWords), "İzmir");
}

} // namespace

int main() {
  setenv("TZ", "UTC", 1);
  identifiers();
  times();
  numbers();
  collation();
  capitals();
  if (failures) {
    printf("%d failure(s)\n", failures);
    return 1;
  }
  printf("Locales are as expected.\n");
  return 0;
}
