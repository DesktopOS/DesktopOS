/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// libc++'s time zones are, upstream, still an experimental interface, which a program declares
// before including any of libc++; -fexperimental-library says the same for a whole program.
#define _LIBCPP_ENABLE_EXPERIMENTAL

#include <base/log.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fcntl.h>
#include <settings/registry.h>
#include <string>
#include <unistd.h>

// Local time in the C library: the zones under /Desktop/Data/Zoneinfo, TZ naming one of them, a
// file or a POSIX TZ string, the system's zone the Time service publishes when TZ is unset, and
// mktime() choosing among readings; and libc++'s std::chrono zones over the same data. Every zone
// is checked against tzcode on the build machine (library/base/mlibc/zone_test.cpp); this checks
// the installed data and how the C library and libc++ choose and use it. See services/time.md.
namespace desktop::zone_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Time zone check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

// The time with its offset and abbreviation, as strftime() writes them, in the zone TZ names.
std::string local(time_t instant, const char *format = "%Y-%m-%d %H:%M:%S %z %Z") {
  struct tm fields{};
  char text[128] = "";
  if (localtime_r(&instant, &fields)) {
    strftime(text, sizeof(text), format, &fields);
  }
  return text;
}

void zoneFiles(Checks &checks) {
  setenv("TZ", "America/New_York", 1);
  checks.check(local(1783000000) == "2026-07-02 09:46:40 -0400 EDT", "New York in July");
  checks.check(local(1767225600) == "2025-12-31 19:00:00 -0500 EST", "New York in December");
  // Past the last transition the file lists, where its footer's rules take over.
  checks.check(local(4118083200) == "2100-06-30 20:00:00 -0400 EDT", "New York in 2100");

  tzset();
  checks.check(!strcmp(tzname[0], "EST") && !strcmp(tzname[1], "EDT") && timezone == 18000 &&
                   daylight,
               "tzset() did not describe New York");

  setenv("TZ", "Asia/Kolkata", 1);
  checks.check(local(0) == "1970-01-01 05:30:00 +0530 IST", "Kolkata at the epoch");

  setenv("TZ", "Australia/Lord_Howe", 1);
  checks.check(local(1767225600) == "2026-01-01 11:00:00 +1100 +11",
               "Lord Howe's half-hour daylight saving time");

  setenv("TZ", ":/Desktop/Data/Zoneinfo/Europe/London", 1);
  checks.check(local(1783000000) == "2026-07-02 14:46:40 +0100 BST", "London by absolute path");
}

void posixStrings(Checks &checks) {
  setenv("TZ", "EST5EDT4,M3.2.0/2,M11.1.0/2", 1);
  checks.check(local(1783000000) == "2026-07-02 09:46:40 -0400 EDT", "a POSIX string in July");

  setenv("TZ", "<+0330>-3:30", 1);
  checks.check(local(0) == "1970-01-01 03:30:00 +0330 +0330", "a fixed angle-bracketed offset");

  // Unknown and empty mean UTC.
  for (const char *tz : {"No/Such_Zone", "", "../../Apps/zsh"}) {
    setenv("TZ", tz, 1);
    checks.check(local(0) == "1970-01-01 00:00:00 +0000 UTC", "an unusable TZ is not UTC");
  }
  unsetenv("TZ");
}

// libc++'s current zone's name, or what went wrong.
std::string currentChronoZone() {
  try {
    return std::string(std::chrono::current_zone()->name());
  } catch (const std::exception &thrown) {
    return thrown.what();
  }
}

// libc++'s std::chrono zones, read from the installed tzdata.zi, and its current zone from TZ.
void chronoZones(Checks &checks) {
  using namespace std::chrono;
  try {
    const auto *york = locate_zone("America/New_York");
    auto info = york->get_info(sys_seconds{seconds{1783000000}});
    checks.check(info.offset == hours{-4} && info.abbrev == "EDT",
                 "std::chrono's New York in July is not EDT");
    checks.check(locate_zone("US/Eastern") == york, "std::chrono's links do not lead to zones");
  } catch (const std::exception &thrown) {
    base::logError("std::chrono's zones failed: %s.", thrown.what());
    ++checks.failures;
  }

  setenv("TZ", "Asia/Kolkata", 1);
  checks.check(currentChronoZone() == "Asia/Kolkata", "std::chrono's current zone is not TZ's");
  unsetenv("TZ");
}

// Waits up to five seconds for local time at the epoch to read `wanted`, as the Time service
// publishes a change to the setting.
bool becomes(const std::string &wanted) {
  for (unsigned tries = 0; tries < 100; ++tries) {
    if (local(0) == wanted) {
      return true;
    }
    timespec pause{0, 50'000'000};
    nanosleep(&pause, nullptr);
  }
  return false;
}

// Whether /etc/localtime and /etc/timezone, which programs that read the system's zone themselves
// look at, name `zone`. See services/files.md#posix-names.
bool namedInEtc(const std::string &zone) {
  char target[256] = {};
  auto length = readlink("/etc/localtime", target, sizeof(target) - 1);

  char name[128] = {};
  ssize_t got = -1;
  int file = open("/etc/timezone", O_RDONLY);
  if (file >= 0) {
    got = read(file, name, sizeof(name) - 1);
    close(file);
  }

  return (length > 0) && (target == "/usr/share/zoneinfo/" + zone) && (got > 0) &&
         (name == zone + "\n");
}

// With TZ unset, the zone system.time names, followed as it changes, and UTC when it names none.
void systemZone(Checks &checks) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.time", error);
  if (!checks.check(store != nullptr, "the time settings could not be opened")) {
    return;
  }

  unsetenv("TZ");
  checks.check(becomes("1970-01-01 00:00:00 +0000 UTC"), "the default system zone is not UTC");
  checks.check(namedInEtc("UTC"), "/etc does not name the default zone");

  checks.check(store->set("zone", settings::Value("Asia/Tokyo"), error) && store->save(error),
               "the zone could not be set");
  checks.check(becomes("1970-01-01 09:00:00 +0900 JST"), "the system zone did not become Tokyo");
  checks.check(currentChronoZone() == "Asia/Tokyo",
               "std::chrono's current zone is not the system's");
  checks.check(namedInEtc("Asia/Tokyo"), "/etc does not name Tokyo");
  tzset();
  checks.check(!strcmp(tzname[0], "JST") && timezone == -32400 && !daylight,
               "tzset() did not describe Tokyo");

  // TZ still wins.
  setenv("TZ", "UTC0", 1);
  checks.check(local(0) == "1970-01-01 00:00:00 +0000 UTC", "TZ did not override the system zone");
  unsetenv("TZ");

  checks.check(store->set("zone", settings::Value("No/Such_Zone"), error) && store->save(error),
               "the zone could not be set");
  checks.check(becomes("1970-01-01 00:00:00 +0000 UTC"),
               "a system zone that is not installed is not UTC");
  checks.check(namedInEtc("UTC"), "/etc does not name UTC for a zone that is not installed");

  checks.check(store->reset("zone", error) && store->save(error), "the zone could not be reset");
  checks.check(becomes("1970-01-01 00:00:00 +0000 UTC"), "the reset system zone is not UTC");
}

void conversions(Checks &checks) {
  setenv("TZ", "America/New_York", 1);

  // 02:30 on 2026-03-08 does not happen; it is taken as 03:30 EDT.
  struct tm gap{};
  gap.tm_year = 126;
  gap.tm_mon = 2;
  gap.tm_mday = 8;
  gap.tm_hour = 2;
  gap.tm_min = 30;
  gap.tm_isdst = -1;
  checks.check(mktime(&gap) == 1772955000 && gap.tm_hour == 3 && gap.tm_isdst == 1,
               "mktime() in the spring gap");

  // 01:30 on 2026-11-01 happens twice; the first, in EDT, unless EST is asked for.
  struct tm twice{};
  twice.tm_year = 126;
  twice.tm_mon = 10;
  twice.tm_mday = 1;
  twice.tm_hour = 1;
  twice.tm_min = 30;
  twice.tm_isdst = -1;
  struct tm later = twice;
  later.tm_isdst = 0;
  checks.check(mktime(&twice) == 1793511000 && twice.tm_isdst == 1,
               "mktime() on the autumn change did not take the first");
  checks.check(mktime(&later) == 1793514600 && later.tm_isdst == 0,
               "mktime() on the autumn change asked for EST");

  // Out-of-range fields carry: the 32nd of December is the 1st of January.
  struct tm carried{};
  carried.tm_year = 125;
  carried.tm_mon = 11;
  carried.tm_mday = 32;
  carried.tm_hour = 12;
  carried.tm_isdst = -1;
  checks.check(mktime(&carried) == 1767286800 && carried.tm_year == 126 && carried.tm_mon == 0 &&
                   carried.tm_mday == 1 && carried.tm_wday == 4 && carried.tm_yday == 0,
               "mktime() did not carry the 32nd of December");

  // timegm() ignores the zone.
  struct tm utc{};
  utc.tm_year = 70;
  utc.tm_mday = 1;
  checks.check(timegm(&utc) == 0 && utc.tm_wday == 4, "timegm() is not UTC");

  unsetenv("TZ");
}
} // namespace
} // namespace desktop::zone_test

int useTimeZones() {
  using namespace desktop::zone_test;
  Checks checks;
  zoneFiles(checks);
  posixStrings(checks);
  chronoZones(checks);
  systemZone(checks);
  conversions(checks);
  return checks.failures;
}
