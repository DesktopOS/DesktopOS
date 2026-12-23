/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "levels.h"
#include <audio/volume.h>
#include <cmath>
#include <cstdio>

// Which volume the master volume is as headphones come and go. See levels.h.
int main() {
  using desktop::audio::Levels;
  auto failures = 0;
  auto check = [&failures](bool holds, const char *what) {
    if (!holds) {
      printf("FAILED: %s\n", what);
      ++failures;
    }
  };

  Levels levels;
  levels.share(20);
  check(levels.volume() == 20, "the settings say how loud the speakers are");
  check(levels.set(25) && levels.volume() == 25, "a change to that is saved");
  levels.use(60);
  check(levels.volume() == 60, "headphones play as loud as they were left");
  check(!levels.set(70) && levels.volume() == 70, "a change to theirs is not saved");
  levels.share(30);
  check(levels.volume() == 70, "the settings do not say how loud they are");
  levels.use(std::nullopt);
  check(levels.volume() == 30, "the speakers are as they were once the headphones are gone");

  using namespace desktop::audio;
  auto near = [](double one, double other) { return std::abs(one - other) < 1e-9; };
  check(near(percentOf(decibelsOf(37)), 37) && percentOf(decibelsOf(0)) == 0 &&
            percentOf(3) == 100 && percentOf(-80) == 0,
        "decibels and percentages turn into each other");

  if (failures) {
    return 1;
  }
  printf("The volume checks passed.\n");
  return 0;
}
