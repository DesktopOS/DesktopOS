/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Host tests of what counts as an interruption
 **********************************************************/
#include "interruptions.h"
#include <cstdio>
#include <cstdlib>

using desktop::audio::Interruptions;
using desktop::audio::Supply;

static void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "Audio interruptions: %s\n", message);
    exit(1);
  }
}

int main() {
  constexpr uint64_t kPeriod = 5333;
  uint64_t now = 1'000'000;

  Supply supply;
  check(!supply.given(now), "a stream's first input was late");
  supply.mixed(true, now += kPeriod);
  check(!supply.given(now), "a stream with input to spare was late");
  supply.mixed(false, now += kPeriod);
  supply.mixed(false, now + kPeriod);
  check(supply.given(now + 2000) == 2000, "a stream that ran out was not late from when it did");
  check(!supply.given(now + 3000), "one gap counted twice");

  supply.mixed(false, now);
  check(!supply.given(now + Supply::kSoon + 1), "a stream that was paused was late");
  supply.mixed(false, now);
  supply.ended();
  check(!supply.given(now + 1), "a stream that said it had ended was late");

  Interruptions interruptions;
  check(interruptions.add(100, now) == 1, "the first was not said");
  check(!interruptions.add(200, now + 1) && !interruptions.add(300, now + 2),
        "those right after it were said one by one");
  check(interruptions.add(400, now + Interruptions::kApart) == 3,
        "those since the last line were not said together");
  check(interruptions.count() == 4 && interruptions.duration() == 1000, "the totals are wrong");
  puts("Audio interruptions passed.");
}
