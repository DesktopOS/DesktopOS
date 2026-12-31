/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Brightness tests
 *   Desktop Core Program
 **********************************************************/
#include "brightness.h"

#include <drawing/transition.h>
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
  check("a step moves a whole step", 50, true, 55);
  check("a step moves a whole step", 50, false, 45);
  check("between steps lands on the next one up", 37, true, 40);
  check("between steps lands on the next one down", 37, false, 35);
  check("the top stays put", 100, true, 100);
  check("the bottom stays put", 0, false, 0);
  check("near the top reaches it", 98, true, 100);
  check("near the bottom reaches it", 2, false, 0);
  check("a value a hair under a step counts as on it", 29.9999999, false, 25);
  check("a value a hair over a step counts as on it", 30.0000001, true, 35);

  auto level = [](const char *what, double percent, uint16_t expected) {
    auto got = desktop::compositor::brightnessLevel(percent);
    if (got != expected) {
      printf("%s: %g%% gave level %u, not %u\n", what, percent, got, expected);
      ++failures;
    }
  };
  level("the brightest is the top level", 100, 0xffff);
  level("the dimmest is level 0", 0, 0);
  level("half is a quarter of the levels", 50, 16384);
  level("a step from the floor is a fine one", 5, 164);
  level("above the range is the brightest", 150, 0xffff);
  level("below the range is the dimmest", -5, 0);
  level("not a number is the brightest", NAN, 0xffff);

  // Firmware's level, without a saved brightness, as the percentage that maps back to it.
  for (uint16_t at : {uint16_t{0}, uint16_t{7}, uint16_t{164}, uint16_t{16384}, uint16_t{40000},
                      uint16_t{0xffff}}) {
    auto percent = desktop::compositor::brightnessPercent(at);
    auto back = desktop::compositor::brightnessLevel(percent);
    if (back != at) {
      printf("level %u is %g%%, which maps back to %u\n", at, percent, back);
      ++failures;
    }
  }
  if (desktop::compositor::brightnessPercent(0xffff) != 100) {
    printf("the top level is not 100%%\n");
    ++failures;
  }

  // A brightness key held down moves the backlight on from where it is, and never back.
  desktop::drawing::Transition lit;
  lit.set(50);
  auto last = lit.value;
  for (uint64_t now = 0, press = 0; now <= 400'000; now += desktop::compositor::kBacklightStep) {
    if ((now >= press) && (lit.target < 80)) {
      lit.to(lit.target + 5, now, desktop::compositor::kBacklightRamp);
      press += 33'000;
    }
    lit.sample(now);
    if ((lit.value < last) || (lit.value - last > 5)) {
      printf("the backlight jumped from %g to %g\n", last, lit.value);
      ++failures;
    }
    last = lit.value;
  }
  if (lit.moving() || (lit.value != 80)) {
    printf("the backlight stopped at %g, not 80\n", lit.value);
    ++failures;
  }
  lit.to(80, 500'000, desktop::compositor::kBacklightRamp);
  if (lit.moving()) {
    printf("the backlight moved to where it was\n");
    ++failures;
  }
  return failures ? 1 : 0;
}
