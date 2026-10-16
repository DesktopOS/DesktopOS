/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Brightness tests
 *   Desktop Core Program
 **********************************************************/
#include "brightness.h"

#include <math.h>
#include <stdio.h>

namespace {

int failures = 0;

void check(const char *what, double percent, bool up, double expected) {
  auto got = desktop::compositor::steppedBrightness(percent, up);
  if (got != expected) {
    printf("%s: %g %s gave %g, not %g\n", what, percent, up ? "up" : "down", got, expected);
    ++failures;
  }
}
} // namespace

int main() {
  check("a step moves a whole step", 50, true, 60);
  check("a step moves a whole step", 50, false, 40);
  check("between steps lands on the next one up", 35, true, 40);
  check("between steps lands on the next one down", 35, false, 30);
  check("the top stays put", 100, true, 100);
  check("the bottom stays put", 0, false, 0);
  check("near the top reaches it", 95, true, 100);
  check("near the bottom reaches it", 5, false, 0);
  check("a value a hair under a step counts as on it", 29.9999999, false, 20);
  check("a value a hair over a step counts as on it", 30.0000001, true, 40);

  auto level = [](const char *what, double percent, uint16_t expected) {
    auto got = desktop::compositor::brightnessLevel(percent);
    if (got != expected) {
      printf("%s: %g%% gave level %u, not %u\n", what, percent, got, expected);
      ++failures;
    }
  };
  level("the brightest is the top level", 100, 0xffff);
  level("the dimmest is level 0", 0, 0);
  level("above the range is the brightest", 150, 0xffff);
  level("below the range is the dimmest", -5, 0);
  level("not a number is the brightest", NAN, 0xffff);
  return failures ? 1 : 0;
}
