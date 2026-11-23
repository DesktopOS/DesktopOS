/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// strptime() is an X/Open function.
#define _GNU_SOURCE

#include <base/async.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/timer.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <iomanip>
#include <langinfo.h>
#include <locale.h>
#include <locale/locale.h>
#include <settings/registry.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

// Writing and reading times in the C library and the programs built on it, and liblocale with the
// installed region settings. Every conversion and flag, and liblocale's formats, are checked on the
// build machine (library/base/mlibc/timeformat_test.cpp, library/locale/locale_test.cpp); this
// checks that the C library, libc++ and a ported program reach that code, and that liblocale reads
// and follows system.region. See library/text.md and library/locale.md.
namespace desktop::locale_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Locale check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

// Wednesday 21 October 2026, 15:04:05 UTC.
constexpr time_t kInstant = 1792595045;

struct tm utcFields() {
  struct tm fields{};
  time_t instant = kInstant;
  gmtime_r(&instant, &fields);
  return fields;
}

void timeFormats(Checks &checks) {
  auto fields = utcFields();
  char text[128];
  strftime(text, sizeof(text), "%G-W%V-%u %s %-d %^a %Q", &fields);
  if (!checks.check(!strcmp(text, "2026-W43-3 1792595045 21 WED %Q"),
                    "strftime() did not write every conversion")) {
    base::logError("strftime() wrote \"%s\".", text);
  }

  auto *c = newlocale(LC_ALL_MASK, "C", nullptr);
  checks.check(c && strftime_l(text, sizeof(text), "%A %B %e", &fields, c) &&
                   !strcmp(text, "Wednesday October 21"),
               "strftime_l() did not write the C locale's names");
  if (c) {
    freelocale(c);
  }

  wchar_t wide[64];
  checks.check(wcsftime(wide, 64, L"%a %b %d %H:%M", &fields) && !wcscmp(wide, L"Wed Oct 21 15:04"),
               "wcsftime() did not write the time");

  struct tm read{};
  const char *end = strptime("2026-10-21T15:04:05+0200 rest", "%FT%T%z", &read);
  checks.check(end && !strcmp(end, " rest") && read.tm_year == 126 && read.tm_mon == 9 &&
                   read.tm_mday == 21 && read.tm_hour == 15 && read.tm_wday == 3 &&
                   read.tm_yday == 293 && read.tm_gmtoff == 7200,
               "strptime() did not read an ISO 8601 time");
  struct tm week{};
  checks.check(strptime("2026 42 3", "%Y %U %w", &week) && week.tm_mon == 9 && week.tm_mday == 21,
               "strptime() did not read a week number");

  std::ostringstream stream;
  stream << std::put_time(&fields, "%u %V %Ey");
  checks.check(stream.str() == "3 43 26", "std::put_time() did not write the conversions");
}

// toybox's date, which passes its format to strftime() as written.
void dateCommand(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "making a pipe failed")) {
    return;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
  const char *arguments[] = {"date", "-u", "-d", "@1792595045", "+%s %u %V %G %-I%P", nullptr};
  pid_t child = -1;
  auto error = posix_spawn(&child, "/Desktop/Tools/toybox", &actions, nullptr,
                           const_cast<char *const *>(arguments), nullptr);
  posix_spawn_file_actions_destroy(&actions);
  close(ends[1]);

  std::string output;
  if (checks.check(!error, "starting toybox failed")) {
    char buffer[256];
    ssize_t got;
    while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
      output.append(buffer, static_cast<size_t>(got));
    }
    int status = 0;
    checks.check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status),
                 "date failed");
  }
  close(ends[0]);
  if (!checks.check(output == "1792595045 3 43 2026 3pm\n", "date did not write the time")) {
    base::logError("date wrote \"%s\".", output.c_str());
  }
}
// The time, as LC_TIME has it, of the instant in UTC.
std::string timeIn(const char *format) {
  auto fields = utcFields();
  char text[160] = "";
  strftime(text, sizeof(text), format, &fields);
  return text;
}

int sign(int value) { return value < 0 ? -1 : value > 0 ? 1 : 0; }

// strcoll's order, and that strxfrm's keys and wcscoll agree with it.
int collated(Checks &checks, const char *a, const char *b, const wchar_t *wideA,
             const wchar_t *wideB) {
  int order = sign(strcoll(a, b));
  char keyA[256];
  char keyB[256];
  bool fit = strxfrm(keyA, a, sizeof(keyA)) < sizeof(keyA) &&
             strxfrm(keyB, b, sizeof(keyB)) < sizeof(keyB);
  checks.check(fit && sign(strcmp(keyA, keyB)) == order, "strxfrm's keys disagree with strcoll");
  checks.check(sign(wcscoll(wideA, wideB)) == order, "wcscoll disagrees with strcoll");
  return order;
}

// Locales from the archive: their names and formats, separators, collation, the hour cycles, and
// the C locale's conventions for a UTF-8 name the archive lacks. See library/locale.md.
void namedLocales(Checks &checks) {
  if (!checks.check(setlocale(LC_ALL, "de_DE.UTF-8") != nullptr, "de_DE.UTF-8 was refused")) {
    return;
  }
  checks.check(!strcmp(nl_langinfo(MON_1), "Januar") && !strcmp(nl_langinfo(CODESET), "UTF-8"),
               "German month names are not German");
  if (!checks.check(timeIn("%x|%X|%c") == "21.10.2026|15:04:05|Mi., 21. Okt. 2026, 15:04:05",
                    "German formats are not German")) {
    base::logError("German formats: %s", timeIn("%x|%X|%c").c_str());
  }
  char number[32];
  snprintf(number, sizeof(number), "%.1f", 1.5);
  checks.check(!strcmp(localeconv()->decimal_point, ",") &&
                   !strcmp(localeconv()->thousands_sep, ".") && !strcmp(number, "1,5") &&
                   strtod("2,5", nullptr) == 2.5,
               "German numbers do not use a decimal comma");
  checks.check(!strcmp(localeconv()->currency_symbol, "\u20ac"),
               "the German currency is not the euro");
  checks.check(collated(checks, "\u00c4pfel", "Birne", L"\u00c4pfel", L"Birne") < 0,
               "German does not sort A with an umlaut among the As");

  checks.check(setlocale(LC_ALL, "sv_SE.UTF-8") != nullptr, "sv_SE.UTF-8 was refused");
  checks.check(collated(checks, "zebra", "\u00e5r", L"zebra", L"\u00e5r") < 0,
               "Swedish does not sort a with a ring after z");

  checks.check(setlocale(LC_ALL, "en_US.UTF-8") != nullptr, "en_US.UTF-8 was refused");
  checks.check(timeIn("%X|%r|%x") == "3:04:05\u202fPM|3:04:05\u202fPM|10/21/2026",
               "American formats are not American");
  checks.check(collated(checks, "apple", "Banana", L"apple", L"Banana") < 0,
               "American collation puts capitals first");
  checks.check(setlocale(LC_ALL, "en_US.UTF-8@h23") != nullptr && timeIn("%X") == "15:04:05",
               "a 24-hour American locale is not 24-hour");

  // A UTF-8 name the archive lacks is the C locale's conventions under that name.
  auto *unknown = setlocale(LC_ALL, "xx_YY.UTF-8");
  checks.check(unknown && !strcmp(unknown, "xx_YY.UTF-8") && !strcmp(nl_langinfo(MON_1), "January"),
               "a UTF-8 name the archive lacks did not select the C locale's conventions");
  checks.check(setlocale(LC_ALL, "C.UTF-8") && sign(strcoll("apple", "Banana")) > 0,
               "C.UTF-8 does not compare code points");
  setlocale(LC_ALL, "C");
}

// setlocale(LC_ALL, "") with LANG unset: the system's locale, as the region settings name it, and
// as they change. The Time service publishes the change, so it is waited for.
void systemLocale(Checks &checks) {
  unsetenv("LANG");
  unsetenv("LC_ALL");
  auto chosen = [] {
    const char *name = setlocale(LC_ALL, "");
    return std::string(name ? name : "(refused)");
  };
  auto becomes = [&](const char *wanted) {
    for (int attempt = 0; attempt < 300 && chosen() != wanted; ++attempt) {
      usleep(10000);
    }
    return chosen() == wanted;
  };

  // Settings persist on the data volume, so a run that stopped part way may have left a change.
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.region", error);
  if (!checks.check(store != nullptr, "the region settings could not be opened")) {
    return;
  }
  checks.check(store->reset("locale", error) && store->reset("hourCycle", error) &&
                   store->save(error),
               "the region settings could not be reset");
  checks.check(becomes("en_US.UTF-8"), "the system's locale is not American by default");
  checks.check(store->set("locale", settings::Value("de-DE"), error) &&
                   store->set("hourCycle", settings::Value("h12"), error) && store->save(error),
               "the region settings could not be changed");
  if (checks.check(becomes("de_DE.UTF-8@h12"), "setlocale did not follow the region settings")) {
    checks.check(timeIn("%X|%B") == "3:04:05\u202fPM|Oktober",
                 "the system's locale's formats are not the settings'");
  }
  checks.check(store->reset("locale", error) && store->reset("hourCycle", error) &&
                   store->save(error),
               "the region settings could not be reset");
  checks.check(becomes("en_US.UTF-8"), "setlocale did not follow the reset region settings");
  setlocale(LC_ALL, "C");
}

// liblocale following system.region: the defaults, then a change made through the store as the
// Settings window makes it, then the defaults again.
base::Task followRegion(base::Executor &executor, Checks &checks) {
  setenv("TZ", "UTC", 1);
  int changes = 0;
  locale::Follower follower(executor, [&changes] { ++changes; });
  checks.check(follower.locale().preferences().tag == "en-US" &&
                   follower.locale().time(kInstant) == "3:04\u202fPM",
               "the region settings are not American by default");

  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.region", error);
  if (!checks.check(store != nullptr, "the region settings could not be opened")) {
    executor.stop();
    co_return;
  }
  checks.check(!store->set("locale", settings::Value("xx-YY"), error),
               "a locale the data does not have was accepted");

  auto timer = base::Timer::create();
  auto waitFor = [&](int count) -> base::Async<bool> {
    for (int waited = 0; changes < count && waited < 300; ++waited) {
      timer.setAfter(std::chrono::microseconds(10000));
      (void)co_await base::Awaitable(executor, timer.handle());
    }
    co_return changes >= count;
  };

  checks.check(store->set("locale", settings::Value("de-DE"), error) &&
                   store->set("hourCycle", settings::Value("h12"), error) && store->save(error),
               "the region settings could not be changed");
  if (checks.check(co_await waitFor(1), "a change to the region settings was not followed")) {
    const auto &german = follower.locale();
    checks.check(german.date(kInstant) == "21.10.2026" && german.time(kInstant) == "3:04\u202fPM",
                 "the changed settings are not followed");
  }

  checks.check(store->reset("locale", error) && store->reset("hourCycle", error) &&
                   store->save(error),
               "the region settings could not be reset");
  checks.check(co_await waitFor(2) && follower.locale().date(kInstant) == "10/21/2026",
               "the reset region settings are not followed");
  unsetenv("TZ");
  executor.stop();
}

void region(Checks &checks) {
  base::Executor executor;
  if (!checks.check(executor.valid(), "no executor")) {
    return;
  }
  executor.spawn(followRegion(executor, checks));
  executor.run();
}
} // namespace
} // namespace desktop::locale_test

int useLocales() {
  using namespace desktop::locale_test;
  Checks checks;
  timeFormats(checks);
  dateCommand(checks);
  namedLocales(checks);
  systemLocale(checks);
  region(checks);
  return checks.failures;
}
