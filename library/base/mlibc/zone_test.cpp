/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Time zone rules, checked
 *   Desktop Base Library
 **********************************************************/
#include "zone.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// tzcode's own localtime.c, from the submodule, built with -Dtime_tz so its functions are named
// tz_* and leave the build machine's C library alone. Its NetBSD interface reads a zone into an
// object of its own, as Rules does.
extern "C" {
void *tz_tzalloc(const char *name);
void tz_tzfree(void *zone);
struct tm *tz_localtime_rz(void *zone, const int64_t *instant, struct tm *into);
int64_t tz_mktime_z(void *zone, struct tm *fields);
}

// zone.cpp on the build machine, against tzcode, the reference implementation, reading the same
// files: every installed zone, over every week from 1900 to 2100, and POSIX TZ strings like those
// the files end with. The build machine's own C library is not the reference, since it may be
// older than the files; macOS's misreads the transitions of zones that changed recently. Run as
// `zone-test DIRECTORY`, DIRECTORY being the tree tools/zoneinfo.py writes.
namespace {
using namespace desktop::base::zone;

int failures = 0;

void fail(const std::string &what) {
  if (++failures <= 40) {
    printf("%s\n", what.c_str());
  }
}

// tzcode's reading of a zone, freed with it.
class Reference {
public:
  explicit Reference(const std::string &name) : zone_(tz_tzalloc(name.c_str())) {}
  ~Reference() {
    if (zone_) {
      tz_tzfree(zone_);
    }
  }
  Reference(const Reference &) = delete;
  Reference &operator=(const Reference &) = delete;

  void *get() const { return zone_; }

private:
  void *zone_;
};

// 1900 to 2100, a week and a few hours apart, so samples fall at every time of day.
std::vector<int64_t> instants() {
  std::vector<int64_t> found;
  for (int64_t at = -2208988800; at < 4102444800; at += 7 * 86400 + 3 * 3600 + 17 * 60 + 13) {
    found.push_back(at);
  }
  return found;
}

void compare(const std::string &name, const Rules &rules, const std::vector<int64_t> &samples) {
  Reference reference(name);
  if (!reference.get()) {
    fail("tzcode did not read " + name);
    return;
  }

  size_t sampled = 0;
  for (auto instant : samples) {
    struct tm wanted{};
    if (!tz_localtime_rz(reference.get(), &instant, &wanted)) {
      continue;
    }
    auto got = rules.at(instant);
    if (got.offset != wanted.tm_gmtoff || got.daylight != (wanted.tm_isdst > 0) ||
        strcmp(got.abbreviation, wanted.tm_zone)) {
      char text[256];
      snprintf(text, sizeof(text), "%s at %lld: got %d %d %s, expected %ld %d %s", name.c_str(),
               static_cast<long long>(instant), got.offset, got.daylight, got.abbreviation,
               static_cast<long>(wanted.tm_gmtoff), wanted.tm_isdst, wanted.tm_zone);
      fail(text);
      return;
    }

    // Converting the local reading back finds the instant, or an earlier one with the same
    // reading where the clocks went back.
    int64_t local = instant + got.offset;
    auto back = rules.fromLocal(local, got.daylight);
    if (back != instant && (back > instant || back + rules.at(back).offset != local)) {
      char text[256];
      snprintf(text, sizeof(text), "%s: local %lld (dst %d) gave %lld, expected %lld", name.c_str(),
               static_cast<long long>(local), got.daylight, static_cast<long long>(back),
               static_cast<long long>(instant));
      fail(text);
      return;
    }

    // With no preference, mktime() chooses as tzcode does, except that of two readings it takes
    // the earlier where tzcode takes the later. tzcode's mktime() is slow, so every third sample.
    if (++sampled % 3) {
      continue;
    }
    struct tm fields = wanted;
    fields.tm_isdst = -1;
    auto chosen = tz_mktime_z(reference.get(), &fields);
    auto ours = rules.fromLocal(local, -1);
    if (chosen != -1 && chosen != ours &&
        (ours > chosen || ours + rules.at(ours).offset != local)) {
      char text[256];
      snprintf(text, sizeof(text), "%s: local %lld gave %lld, tzcode %lld", name.c_str(),
               static_cast<long long>(local), static_cast<long long>(ours),
               static_cast<long long>(chosen));
      fail(text);
      return;
    }
  }
}

void calendar() {
  for (int64_t days = -800000; days < 800000; days += 37) {
    int64_t year = 0;
    unsigned month = 0;
    unsigned day = 0;
    civilFromDays(days, year, month, day);
    if (daysFromCivil(year, month, day) != days) {
      fail("calendar does not round-trip at day " + std::to_string(days));
      return;
    }
  }
  if (daysFromCivil(2026, 10, 13) != 20739 || daysFromCivil(1900, 1, 1) != -25567) {
    fail("calendar dates are wrong");
  }
}

void posixStrings(const std::vector<int64_t> &samples) {
  for (const char *text : {"UTC0", "EST5EDT,M3.2.0,M11.1.0", "AEST-10AEDT,M10.1.0,M4.1.0/3",
                           "<+0330>-3:30", "IST-2IDT,M3.4.4/26,M10.5.0", "EST5EDT,0/0,J365/25",
                           "NZST-12NZDT,M9.5.0,M4.1.0/3", "<-03>3<-02>,M3.5.0/-2,M10.5.0/-1"}) {
    Rules rules;
    if (!rules.loadPosix(text)) {
      fail(std::string("did not parse ") + text);
      continue;
    }
    compare(text, rules, samples);
  }

  for (const char *text : {"", "UT", "EST", "EST5EDT,M3", "EST5,M3.2.0,M11.1.0", "<>0", "EST25",
                           "EST5EDT,M13.1.0,M11.1.0", "EST5EDT,M3.2.0,M11.1.0,"}) {
    Posix parsed;
    if (parsePosix(text, strlen(text), parsed)) {
      fail(std::string("parsed ") + text);
    }
  }

  // A daylight name with no dates takes the United States' rules.
  Rules defaulted;
  if (!defaulted.loadPosix("EST5EDT") || defaulted.at(1783000000).offset != -4 * 3600) {
    fail("EST5EDT did not take the default rules");
  }
}

// Readings that happen twice or never in New York, which the samples above step over.
void ambiguity(const std::filesystem::path &directory) {
  std::ifstream file(directory / "America/New_York", std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
  Rules rules;
  if (!rules.loadTzif(bytes.data(), bytes.size())) {
    fail("America/New_York did not load");
    return;
  }

  // 2026-03-08 02:30 does not happen: clocks go from 02:00 EST to 03:00 EDT, at 07:00 UTC.
  int64_t gap = daysFromCivil(2026, 3, 8) * 86400 + 2 * 3600 + 1800;
  int64_t change = daysFromCivil(2026, 3, 8) * 86400 + 7 * 3600;
  if (rules.fromLocal(gap, -1) != change + 1800) {
    fail("02:30 in the spring gap is not 03:30 EDT");
  }
  if (rules.fromLocal(gap, 1) != change - 1800) {
    fail("02:30 in the spring gap asked as EDT is not 01:30 EST");
  }

  // 2026-11-01 01:30 happens twice: EDT, then an hour later EST.
  int64_t twice = daysFromCivil(2026, 11, 1) * 86400 + 3600 + 1800;
  if (rules.fromLocal(twice, -1) != twice + 4 * 3600) {
    fail("01:30 on the autumn change is not the earlier, EDT");
  }
  if (rules.fromLocal(twice, 0) != twice + 5 * 3600) {
    fail("01:30 on the autumn change asked as EST is not the later");
  }

  // Noon in July asked as standard time is 13:00 EDT.
  int64_t noon = daysFromCivil(2026, 7, 1) * 86400 + 12 * 3600;
  if (rules.fromLocal(noon, 0) != noon + 5 * 3600) {
    fail("noon in July asked as EST is not 13:00 EDT");
  }

  if (rules.standard().offset != -5 * 3600 || strcmp(rules.standard().abbreviation, "EST") ||
      strcmp(rules.daylight().abbreviation, "EDT") || !rules.hasDaylight()) {
    fail("New York's standard and daylight times are wrong");
  }
}
} // namespace

int main(int count, char **arguments) {
  if (count != 2) {
    fprintf(stderr, "usage: zone-test DIRECTORY\n");
    return 2;
  }
  std::filesystem::path directory = std::filesystem::absolute(arguments[1]);
  auto samples = instants();

  calendar();
  posixStrings(samples);
  ambiguity(directory);

  // Rules that refuse a file leave what they had.
  Rules kept;
  kept.loadPosix("EST5");
  uint8_t garbage[64] = "TZif2";
  if (kept.loadTzif(garbage, sizeof(garbage)) || kept.at(0).offset != -5 * 3600) {
    fail("a malformed file replaced the rules");
  }

  size_t zones = 0;
  for (const auto &entry : std::filesystem::recursive_directory_iterator(directory)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    auto name = entry.path().lexically_relative(directory).string();
    if (name.find('.') != std::string::npos || name[0] == '+') {
      continue;
    }

    std::ifstream file(entry.path(), std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    Rules rules;
    if (!rules.loadTzif(bytes.data(), bytes.size())) {
      fail(name + " did not load");
      continue;
    }

    compare(entry.path().string(), rules, samples);
    ++zones;
  }

  if (zones < 400) {
    fail("only " + std::to_string(zones) + " zones in " + directory.string());
  }

  printf("%zu zones checked, %d failures\n", zones, failures);
  return failures ? 1 : 0;
}
