/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Carried window placement tests
 *   Desktop Core Program
 **********************************************************/
#include "placements.h"

#include <stdio.h>

namespace {

using desktop::window::kPlacementMicroseconds;
using Placements = desktop::compositor::Placements<int>;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// A place is the program's that left it, used once, and only while it is fresh.
void testOnce() {
  Placements placements;
  auto number = placements.keep(7, 42, 1'000'000);
  check(number != 0, "a place is named by a number that is not zero");
  check(!placements.take(number, 8, 1'000'000), "another program taking the place");
  check(placements.take(number, 7, 1'000'000 + kPlacementMicroseconds - 1) == 42,
        "the program taking the place it left");
  check(!placements.take(number, 7, 1'000'000), "taking a place a second time");
  check(!placements.take(0, 7, 1'000'000), "zero names no place");

  number = placements.keep(7, 43, 1'000'000);
  check(!placements.take(number, 7, 1'000'000 + kPlacementMicroseconds),
        "taking a place once it has lapsed");
  check(!placements.take(number, 7, 1'000'000), "a lapsed place tried is used up");
}

// Each drag leaves a place of its own.
void testSeveral() {
  Placements placements;
  auto first = placements.keep(7, 1, 1'000'000);
  auto second = placements.keep(7, 2, 1'000'000);
  check(first != second, "two places have two numbers");
  check(placements.take(second, 7, 1'000'000) == 2, "the second place");
  check(placements.take(first, 7, 1'000'000) == 1, "and the first, still held");
}

// What is held is bounded: the oldest place goes first, as do lapsed ones.
void testBounded() {
  Placements placements;
  uint32_t numbers[Placements::kMaximum + 1];
  for (size_t index = 0; index <= Placements::kMaximum; ++index) {
    numbers[index] = placements.keep(index, static_cast<int>(index), 1'000'000);
  }
  check(!placements.take(numbers[0], 0, 1'000'000), "the oldest of too many places is forgotten");
  check(placements.take(numbers[1], 1, 1'000'000) == 1, "the next oldest is kept");
  check(placements.take(numbers[Placements::kMaximum], Placements::kMaximum, 1'000'000) ==
            static_cast<int>(Placements::kMaximum),
        "the newest is kept");
}
} // namespace

int main() {
  testOnce();
  testSeveral();
  testBounded();
  if (failures) {
    fprintf(stderr, "%d carried window placement checks failed.\n", failures);
    return 1;
  }
  return 0;
}
