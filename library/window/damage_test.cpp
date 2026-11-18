/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tests the damage a GPU-drawn frame reports
 *   Desktop Libraries
 **********************************************************/
#include "damage.h"
#include <cstdio>

int main() {
  using desktop::window::clippedDamage;
  int failures = 0;
  auto check = [&](bool condition, const char *what) {
    if (!condition) {
      std::printf("  failed: %s\n", what);
      ++failures;
    }
  };

  auto whole = clippedDamage(nullptr, 0, 640, 480);
  check(whole.size() == 1 && whole[0].x == 0 && whole[0].y == 0 && whole[0].width == 640 &&
            whole[0].height == 480,
        "no rectangles means all of the buffer");

  desktop_window_rectangle inside[] = {{10, 20, 30, 40}, {100, 100, 5, 5}};
  auto kept = clippedDamage(inside, 2, 640, 480);
  check(kept.size() == 2 && kept[1].x == 100 && kept[1].width == 5, "rectangles inside are kept");

  desktop_window_rectangle overhanging[] = {{-10, -10, 30, 30}, {630, 470, 50, 50}};
  auto clipped = clippedDamage(overhanging, 2, 640, 480);
  check(clipped.size() == 2 && clipped[0].x == 0 && clipped[0].width == 20 &&
            clipped[0].height == 20 && clipped[1].x == 630 && clipped[1].width == 10 &&
            clipped[1].height == 10,
        "rectangles are clipped to the buffer");

  desktop_window_rectangle outside[] = {{700, 0, 10, 10}, {0, 0, 0, 10}};
  auto none = clippedDamage(outside, 2, 640, 480);
  check(none.size() == 1 && none[0].width == 640 && none[0].height == 480,
        "nothing left after clipping means all of the buffer");

  desktop_window_rectangle many[DESKTOP_WINDOW_MOST_DAMAGE + 1];
  for (int index = 0; index <= DESKTOP_WINDOW_MOST_DAMAGE; ++index) {
    many[index] = {index * 10, index * 5, 4, 4};
  }
  auto bounded = clippedDamage(many, DESKTOP_WINDOW_MOST_DAMAGE + 1, 640, 480);
  check(bounded.size() == 1 && bounded[0].x == 0 && bounded[0].y == 0 &&
            bounded[0].width == DESKTOP_WINDOW_MOST_DAMAGE * 10 + 4 &&
            bounded[0].height == DESKTOP_WINDOW_MOST_DAMAGE * 5 + 4,
        "too many rectangles become the one bounding them");

  auto fewEnough = clippedDamage(many, DESKTOP_WINDOW_MOST_DAMAGE, 640, 480);
  check(fewEnough.size() == DESKTOP_WINDOW_MOST_DAMAGE, "up to the most are passed as they are");

  std::printf("Window surface damage: %d failures\n", failures);
  return failures != 0;
}
