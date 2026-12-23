/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "soundclock.h"
#include <cstdio>

// The clock a film's pictures follow. See soundclock.h.
int main() {
  using desktop::ui::files::previewer::SoundClock;
  auto failures = 0;
  auto check = [&failures](bool holds, const char *what) {
    if (!holds) {
      printf("FAILED: %s\n", what);
      ++failures;
    }
  };

  SoundClock clock;
  clock.start(0);
  check(clock.position(5'000'000) == 0, "nothing taken yet, the clock stands at the start");

  // Buffers of 20 ms, taken as fast as they are played, 250 ms from being heard.
  int64_t now = 5'000'000, taken = 0;
  auto take = [&] {
    taken += 20'000;
    clock.took(taken, 250'000, now);
  };
  take();
  check(clock.position(now) == 0, "sound on its way is not heard yet");
  auto steady = true;
  auto last = clock.position(now);
  for (int each = 0; each < 100; ++each) {
    now += 10'000;
    auto halfway = clock.position(now);
    now += 10'000;
    take();
    auto at = clock.position(now);
    steady = steady && (halfway >= last) && (at >= halfway);
    last = at;
  }
  check(steady, "the clock never goes back while the sound plays on");
  check(last == taken - 250'000, "the clock is behind what was taken by the latency");
  check(clock.position(now + 7'000) == last + 7'000, "between buffers, time goes on");
  check(clock.position(now + 10'000'000) == taken, "a stalled service holds the clock");

  // Moved to headphones that take longer, the clock waits for them.
  clock.took(taken, 400'000, now);
  check(clock.position(now) == taken - 400'000, "a longer latency sets the clock back");

  clock.start(60'000'000);
  check(clock.position(now) == 60'000'000, "after a seek, the clock is where it went");
  clock.took(60'020'000, 250'000, now);
  check(clock.position(now) == 60'000'000 && clock.position(now + 240'000) == 60'010'000,
        "and stands there until the sound from there is heard");

  if (failures) {
    return 1;
  }
  printf("The film clock's checks passed.\n");
  return 0;
}
