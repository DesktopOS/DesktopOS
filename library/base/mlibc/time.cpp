/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clocks, calendars and time zones
 *   Desktop Base Library
 **********************************************************/
// clock, timespec_get and asctime_r come from mlibc's options/ansi/generic/time.cpp (MIT), which
// takes the first two from musl (MIT, its notice in mlibc's LICENSE) and asctime_r from Sortix
// (ISC).
#include "hostname.h"
#include "timeformat.h"
#include "users.h"
#include "zone.h"

#include <base/files.h>
#include <base/region.h>
#include <base/username.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <frg/mutex.hpp>
#include <langinfo.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/locale.hpp>
#include <mlibc/lock.hpp>

// mlibc's time functions, in place of its options/ansi/generic/time.cpp and
// options/posix/generic/time.cpp: the clocks and the calendar as mlibc has them, local time from
// zone.h's rules, chosen as services/time.md describes, and writing and reading times with
// timeformat.h over the locale's LC_TIME. A TZ that is set wins; otherwise local time is the
// system's zone, which the Time service publishes on the page that also names the system's locale.

// What tzset() reports. Before it runs, UTC.
int daylight;
long timezone;
char *tzname[2] = {const_cast<char *>("UTC"), const_cast<char *>("UTC")};

namespace zone = desktop::base::zone;
namespace timeformat = desktop::base::timeformat;

namespace {

// The installed zones, as the build puts them: ports/tz.
constexpr char kZoneDirectory[] = "/Desktop/Data/Zoneinfo";

// No zone's file is near this; anything larger is not one.
constexpr size_t kFileLimit = 256 * 1024;

// Guards everything below, and the variables above.
FutexLock zoneLock;
zone::Rules zoneRules;

// The TZ the rules were chosen for, so they are chosen again only when it changes. A value too long
// to keep is chosen again every time.
constexpr size_t kChosenLimit = 256;
char chosenFor[kChosenLimit];
bool chosen = false;
bool chosenUnset = false;

bool loadFile(const char *path) {
  int descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return false;
  }

  auto *buffer = static_cast<uint8_t *>(malloc(kFileLimit));
  size_t size = 0;
  bool complete = false;
  while (buffer && size < kFileLimit) {
    auto count = read(descriptor, buffer + size, kFileLimit - size);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      complete = count == 0;
      break;
    }
    size += static_cast<size_t>(count);
  }
  close(descriptor);

  bool loaded = complete && zoneRules.loadTzif(buffer, size);
  free(buffer);
  return loaded;
}

// A zone's file: an absolute path, or a name such as America/New_York under TZDIR or the system's
// directory. A name reaching out of the directory with .. is refused.
bool loadNamed(const char *name) {
  if (*name == '/') {
    return loadFile(name);
  }
  if (strstr(name, "..")) {
    return false;
  }

  const char *directory = getenv("TZDIR");
  if (!directory || *directory != '/') {
    directory = kZoneDirectory;
  }
  char path[PATH_MAX];
  auto length = snprintf(path, sizeof(path), "%s/%s", directory, name);
  return length > 0 && static_cast<size_t>(length) < sizeof(path) && loadFile(path);
}

// Sets what tzset() reports from the rules.
void describe() {
  auto standard = zoneRules.standard();
  auto summer = zoneRules.daylight();
  tzname[0] = const_cast<char *>(standard.abbreviation);
  tzname[1] = const_cast<char *>(summer.abbreviation);
  timezone = -standard.offset;
  daylight = zoneRules.hasDaylight();
}

// TZ as tzcode reads it: a zone's file if there is one by that name, and otherwise a POSIX TZ
// string. A leading colon is dropped, and empty or unusable means UTC.
void choose(const char *tz) {
  if (*tz == ':') {
    ++tz;
  }
  if (!*tz || (!loadNamed(tz) && !zoneRules.loadPosix(tz))) {
    zoneRules.reset();
  }
  describe();
}

// The Time service's page, once it has been had. Asking for it is a message, so while it cannot be
// had it is asked for again at most once a minute.
constexpr int64_t kSystemRetrySeconds = 60;
const desktop::base::PublishedRegion *systemPage = nullptr;
int64_t systemRetry = INT64_MIN;

// The page the rules were last loaded from, and its count then.
const desktop::base::PublishedRegion *chosenPage = nullptr;
uint32_t chosenSequence = 0;

const desktop::base::PublishedRegion *findSystemPage() {
  if (systemPage) {
    return systemPage;
  }

  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  if (now.tv_sec < systemRetry) {
    return nullptr;
  }
  systemRetry = now.tv_sec + kSystemRetrySeconds;

  const auto *files = desktop::base::fileOperations();
  const desktop::base::PublishedRegion *page = nullptr;
  if (files && files->systemRegion && !files->systemRegion(&page)) {
    systemPage = page;
  }
  return systemPage;
}

// Loads the zone on the page, unless the service was rewriting it, as the page's count says. An
// empty zone is UTC.
bool loadPage(const desktop::base::PublishedRegion &page, uint32_t &sequence) {
  sequence = __atomic_load_n(&page.sequence, __ATOMIC_ACQUIRE);
  auto length = __atomic_load_n(&page.length, __ATOMIC_RELAXED);
  if ((sequence & 1) || length > sizeof(page.data)) {
    return false;
  }

  auto *copy = static_cast<uint8_t *>(malloc(length ? length : 1));
  if (!copy) {
    return false;
  }
  memcpy(copy, page.data, length);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  bool settled = __atomic_load_n(&page.sequence, __ATOMIC_RELAXED) == sequence;
  if (settled && (!length || !zoneRules.loadTzif(copy, length))) {
    zoneRules.reset();
  }
  free(copy);
  return settled;
}

// The system's zone, when TZ is not set: the Time service's, or UTC while it cannot be had.
void chooseSystem(const desktop::base::PublishedRegion *page) {
  uint32_t sequence = 0;
  bool loaded = false;
  // The service writes a few kilobytes between its counts, so a reader that catches it writing
  // succeeds within a few tries.
  for (unsigned attempt = 0; page && !loaded && attempt < 1000; ++attempt) {
    loaded = loadPage(*page, sequence);
  }
  if (!loaded) {
    zoneRules.reset();
  }
  describe();

  chosenPage = page;
  chosenSequence = loaded ? sequence : 0;
}

// Chooses the rules again if TZ, or the system's zone when it is unset, has changed. Called with
// the lock held, before every conversion, so a program that changes TZ need not call tzset()
// itself, and a change of the system's zone reaches every program without a message.
void refresh() {
  const char *tz = getenv("TZ");

  // Loading may fail along the way without the conversion failing.
  int saved = errno;
  if (!tz) {
    const auto *page = findSystemPage();
    if (!chosen || !chosenUnset || page != chosenPage ||
        (page && __atomic_load_n(&page->sequence, __ATOMIC_ACQUIRE) != chosenSequence)) {
      chooseSystem(page);
      chosen = true;
      chosenUnset = true;
    }
  } else if (!chosen || chosenUnset || strcmp(tz, chosenFor)) {
    choose(tz);
    chosenUnset = false;
    chosen = strlen(tz) < kChosenLimit;
    if (chosen) {
      strcpy(chosenFor, tz);
    }
  }
  errno = saved;
}

// Seconds since the epoch of a struct tm's fields as if they were UTC, with any out of their
// ranges carried into the next, as mktime() and timegm() take them. Every int field fits.
// A locale's LC_TIME as timeformat.h takes it.
timeformat::Names namesOf(mlibc::localeinfo *locale) {
  // Straight from the category: nl_langinfo() reports the era formats missing, though a locale may
  // have them.
  auto item = [locale](nl_item which) { return locale->time.get(which).asString().data(); };
  timeformat::Names names{};
  for (int i = 0; i < 7; ++i) {
    names.abbreviatedDays[i] = item(ABDAY_1 + i);
    names.days[i] = item(DAY_1 + i);
  }
  for (int i = 0; i < 12; ++i) {
    names.abbreviatedMonths[i] = item(ABMON_1 + i);
    names.months[i] = item(MON_1 + i);
  }
  names.am = item(AM_STR);
  names.pm = item(PM_STR);
  names.dateTime = item(D_T_FMT);
  names.date = item(D_FMT);
  names.time = item(T_FMT);
  names.time12 = item(T_FMT_AMPM);
  names.eraDateTime = item(ERA_D_T_FMT);
  names.eraDate = item(ERA_D_FMT);
  names.eraTime = item(ERA_T_FMT);
  return names;
}

int utf8Encode(uint32_t value, char *into) {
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
  into[0] = static_cast<char>(0xF0 | (value >> 18 & 0x07));
  into[1] = static_cast<char>(0x80 | (value >> 12 & 0x3F));
  into[2] = static_cast<char>(0x80 | (value >> 6 & 0x3F));
  into[3] = static_cast<char>(0x80 | (value & 0x3F));
  return 4;
}

uint32_t utf8Decode(const char *&text) {
  auto first = static_cast<unsigned char>(*text++);
  if (first < 0xC0) {
    return first;
  }
  int more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : 1;
  uint32_t value = first & (0x3F >> more);
  for (int i = 0; i < more && (static_cast<unsigned char>(*text) & 0xC0) == 0x80; ++i) {
    value = value << 6 | (static_cast<unsigned char>(*text++) & 0x3F);
  }
  return value;
}

int64_t secondsOf(const struct tm &fields) {
  int64_t year = int64_t{fields.tm_year} + 1900 + zone::floorDivide(fields.tm_mon, 12);
  auto month = static_cast<unsigned>(zone::floorModulo(fields.tm_mon, 12)) + 1;
  int64_t days = zone::daysFromCivil(year, month, 1) + fields.tm_mday - 1;
  return days * 86400 + int64_t{fields.tm_hour} * 3600 + int64_t{fields.tm_min} * 60 +
         fields.tm_sec;
}

// Fills in a struct tm for `seconds` past the epoch in local time `type`. False if the year does
// not fit.
bool breakDown(time_t instant, const zone::Type &type, struct tm &into) {
  int64_t seconds = 0;
  if (__builtin_add_overflow(int64_t{instant}, int64_t{type.offset}, &seconds)) {
    return false;
  }

  int64_t days = zone::floorDivide(seconds, 86400);
  int64_t within = seconds - days * 86400;
  int64_t year = 0;
  unsigned month = 0;
  unsigned day = 0;
  zone::civilFromDays(days, year, month, day);
  if (year - 1900 > INT_MAX || year - 1900 < INT_MIN) {
    return false;
  }

  into.tm_sec = static_cast<int>(within % 60);
  into.tm_min = static_cast<int>(within / 60 % 60);
  into.tm_hour = static_cast<int>(within / 3600);
  into.tm_mday = static_cast<int>(day);
  into.tm_mon = static_cast<int>(month) - 1;
  into.tm_year = static_cast<int>(year - 1900);
  into.tm_wday = static_cast<int>(zone::floorModulo(days + 4, 7));
  into.tm_yday = static_cast<int>(days - zone::daysFromCivil(year, 1, 1));
  into.tm_isdst = type.daylight;
  into.tm_gmtoff = type.offset;
  into.tm_zone = type.abbreviation;
  return true;
}
} // namespace

// Function taken from musl
clock_t clock(void) {
  struct timespec ts;

  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts))
    return -1;

  if (ts.tv_sec > LONG_MAX / 1000000 || ts.tv_nsec / 1000 > LONG_MAX - 1000000 * ts.tv_sec)
    return -1;

  return ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

double difftime(time_t a, time_t b) { return static_cast<double>(a - b); }

/* There is no other implemented value than TIME_UTC; all other values
 * are considered erroneous. */
// Function taken from musl
int timespec_get(struct timespec *ts, int base) {
  if (base != TIME_UTC)
    return 0;
  int ret = clock_gettime(CLOCK_REALTIME, ts);
  return ret < 0 ? 0 : base;
}

char *asctime(const struct tm *ptr) {
  static char buf[26];
  return asctime_r(ptr, buf);
}

char *ctime(const time_t *timer) {
  struct tm *tm = localtime(timer);
  if (!tm) {
    return nullptr;
  }
  return asctime(tm);
}

struct tm *gmtime(const time_t *unix_gmt) {
  static thread_local struct tm per_thread_tm;
  return gmtime_r(unix_gmt, &per_thread_tm);
}

struct tm *localtime(const time_t *unix_gmt) {
  static thread_local struct tm per_thread_tm;
  return localtime_r(unix_gmt, &per_thread_tm);
}

size_t strftime(char *__restrict dest, size_t max_size, const char *__restrict format,
                const struct tm *__restrict tm) {
  return timeformat::format(dest, max_size, format, *tm, namesOf(mlibc::getActiveLocale()));
}

size_t strftime_l(char *__restrict dest, size_t max_size, const char *__restrict format,
                  const struct tm *__restrict tm, locale_t locale) {
  return timeformat::format(dest, max_size, format, *tm,
                            namesOf(static_cast<mlibc::localeinfo *>(locale)));
}

// strftime() between wide strings: wchar_t is a code point, so the format goes to UTF-8 and the
// result comes back.
size_t wcsftime(wchar_t *__restrict dest, size_t max_size, const wchar_t *__restrict format,
                const struct tm *__restrict tm) {
  size_t needed = 1;
  for (const wchar_t *at = format; *at; ++at) {
    needed += 4;
  }
  auto *narrowFormat = static_cast<char *>(malloc(needed));
  size_t room = max_size * 4 + 1;
  auto *narrow = static_cast<char *>(malloc(room));
  size_t written = 0;
  if (narrowFormat && narrow) {
    char *out = narrowFormat;
    for (const wchar_t *at = format; *at; ++at) {
      out += utf8Encode(static_cast<uint32_t>(*at), out);
    }
    *out = '\0';
    if (timeformat::format(narrow, room, narrowFormat, *tm, namesOf(mlibc::getActiveLocale()))) {
      const char *in = narrow;
      while (*in && written < max_size) {
        dest[written++] = static_cast<wchar_t>(utf8Decode(in));
      }
      if (*in || written == max_size) {
        written = 0;
      } else {
        dest[written] = L'\0';
      }
    }
  }
  free(narrowFormat);
  free(narrow);
  return written;
}

char *strptime(const char *__restrict s, const char *__restrict format, struct tm *__restrict tm) {
  return timeformat::parse(s, format, *tm, namesOf(mlibc::getActiveLocale()));
}

int clock_getcpuclockid(pid_t, clockid_t *) { return ENOSYS; }

namespace mlibc {
// The system's locale for setlocale(category, "") when LANG is unset (the setlocale overlay in
// tools/mlibc-overlay.py): the C library's name for the locale the region settings choose, from the
// Time service's page, or C.UTF-8 while the page cannot be had. Valid until the next call;
// setlocale copies it. See library/locale.md#the-c-library.
const char *systemLocale() {
  static char name[sizeof(desktop::base::PublishedRegion::locale)];
  frg::unique_lock<FutexLock> guard(zoneLock);
  bool copied = false;
  if (const auto *page = findSystemPage()) {
    for (unsigned attempt = 0; !copied && attempt < 1000; ++attempt) {
      auto sequence = __atomic_load_n(&page->sequence, __ATOMIC_ACQUIRE);
      memcpy(name, page->locale, sizeof(name));
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      copied = !(sequence & 1) && __atomic_load_n(&page->sequence, __ATOMIC_RELAXED) == sequence;
    }
  }
  name[sizeof(name) - 1] = '\0';
  if (!copied || !name[0]) {
    strcpy(name, "C.UTF-8");
  }
  return name;
}

// See hostname.h.
void systemHostName(char (&name)[sizeof(desktop::base::PublishedRegion::host)]) {
  frg::unique_lock<FutexLock> guard(zoneLock);
  bool copied = false;
  if (const auto *page = findSystemPage()) {
    for (unsigned attempt = 0; !copied && attempt < 1000; ++attempt) {
      auto sequence = __atomic_load_n(&page->sequence, __ATOMIC_ACQUIRE);
      memcpy(name, page->host, sizeof(name));
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      copied = !(sequence & 1) && __atomic_load_n(&page->sequence, __ATOMIC_RELAXED) == sequence;
    }
  }
  name[sizeof(name) - 1] = '\0';
  if (!copied || !name[0]) {
    strcpy(name, "desktop");
  }
}

// See users.h.
void systemUserName(char (&name)[sizeof(desktop::base::PublishedRegion::user)]) {
  frg::unique_lock<FutexLock> guard(zoneLock);
  bool copied = false;
  if (const auto *page = findSystemPage()) {
    for (unsigned attempt = 0; !copied && attempt < 1000; ++attempt) {
      auto sequence = __atomic_load_n(&page->sequence, __ATOMIC_ACQUIRE);
      memcpy(name, page->user, sizeof(name));
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      copied = !(sequence & 1) && __atomic_load_n(&page->sequence, __ATOMIC_RELAXED) == sequence;
    }
  }
  name[sizeof(name) - 1] = '\0';
  if (!copied || !name[0]) {
    strcpy(name, desktop::base::kDefaultUserName);
  }
}
} // namespace mlibc

void tzset(void) {
  frg::unique_lock<FutexLock> guard(zoneLock);
  refresh();
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
  if (req->tv_sec < 0 || req->tv_nsec > 999999999 || req->tv_nsec < 0) {
    errno = EINVAL;
    return -1;
  }

  struct timespec tmp = *req;

  int e = mlibc::sysdep_or_panic<Sleep>(&tmp.tv_sec, &tmp.tv_nsec);
  if (!e)
    return 0;
  else if (e == EINTR && rem)
    *rem = tmp;

  errno = e;
  return -1;
}

int clock_getres(clockid_t clockid, struct timespec *res) {
  if (int e = mlibc::sysdep_or_enosys<ClockGetres>(clockid, &res->tv_sec, &res->tv_nsec); e) {
    errno = e;
    return -1;
  }
  return 0;
}

int clock_gettime(clockid_t clock, struct timespec *time) {
  if (int e = mlibc::sysdep<ClockGet>(clock, &time->tv_sec, &time->tv_nsec); e) {
    errno = e;
    return -1;
  }
  return 0;
}

// Returns an error number rather than setting errno, as POSIX has it.
int clock_nanosleep(clockid_t clockid, int flags, const struct timespec *req,
                    struct timespec *rem) {
  if (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC) {
    return EINVAL;
  }

  struct timespec relative = *req;
  if (flags & TIMER_ABSTIME) {
    time_t secs = 0;
    long nanos = 0;
    if (int e = mlibc::sysdep<ClockGet>(clockid, &secs, &nanos); e) {
      return e;
    }
    if (secs > req->tv_sec || (secs == req->tv_sec && nanos >= req->tv_nsec)) {
      return 0;
    }
    relative.tv_sec = req->tv_sec - secs;
    relative.tv_nsec = req->tv_nsec - nanos;
    if (relative.tv_nsec < 0) {
      relative.tv_sec -= 1;
      relative.tv_nsec += 1000000000;
    }
    // An absolute sleep reports nothing remaining.
    rem = nullptr;
  }

  int saved = errno;
  int result = nanosleep(&relative, rem) ? errno : 0;
  errno = saved;
  return result;
}

int clock_settime(clockid_t clock, const struct timespec *time) {
  if (int e = mlibc::sysdep_or_enosys<ClockSet>(clock, time->tv_sec, time->tv_nsec); e) {
    errno = e;
    return -1;
  }
  return 0;
}

time_t time(time_t *out) {
  time_t secs;
  long nanos;
  if (int e = mlibc::sysdep<ClockGet>(CLOCK_REALTIME, &secs, &nanos); e) {
    errno = e;
    return (time_t)-1;
  }
  if (out)
    *out = secs;
  return secs;
}

struct tm *gmtime_r(const time_t *unix_gmt, struct tm *res) {
  if (!breakDown(*unix_gmt, zone::Type(), *res)) {
    errno = EOVERFLOW;
    return nullptr;
  }
  return res;
}

struct tm *localtime_r(const time_t *unix_gmt, struct tm *res) {
  zone::Type type;
  {
    frg::unique_lock<FutexLock> guard(zoneLock);
    refresh();
    type = zoneRules.at(*unix_gmt);
  }

  if (!breakDown(*unix_gmt, type, *res)) {
    errno = EOVERFLOW;
    return nullptr;
  }
  return res;
}

time_t mktime(struct tm *tm) {
  auto local = secondsOf(*tm);
  int64_t instant = 0;
  zone::Type type;
  {
    frg::unique_lock<FutexLock> guard(zoneLock);
    refresh();
    instant = zoneRules.fromLocal(local, tm->tm_isdst);
    type = zoneRules.at(instant);
  }

  struct tm normalized;
  if (!breakDown(instant, type, normalized)) {
    errno = EOVERFLOW;
    return (time_t)-1;
  }
  *tm = normalized;
  return instant;
}

time_t timelocal(struct tm *tm) { return mktime(tm); }

time_t timegm(struct tm *tm) {
  auto instant = secondsOf(*tm);
  struct tm normalized;
  if (!breakDown(instant, zone::Type(), normalized)) {
    errno = EOVERFLOW;
    return (time_t)-1;
  }
  *tm = normalized;
  return instant;
}

// This implementation of asctime_r is taken from sortix
char *asctime_r(const struct tm *tm, char *buf) {
  static char weekday_names[7][4] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static char month_names[12][4] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  sprintf(buf, "%.3s %.3s%3d %.2d:%.2d:%.2d %d\n", weekday_names[tm->tm_wday],
          month_names[tm->tm_mon], tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
          tm->tm_year + 1900);
  return buf;
}

char *ctime_r(const time_t *clock, char *buf) {
  struct tm local;
  if (!localtime_r(clock, &local)) {
    return nullptr;
  }
  return asctime_r(&local, buf);
}
