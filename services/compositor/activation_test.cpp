/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window activation tests
 *   Desktop Core Program
 **********************************************************/
#include "activation.h"

#include <stdio.h>

namespace {

using desktop::compositor::Activations;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// A program allowed to activate may, once, and only within the lifetime; another program may not.
void testOnce() {
  Activations activations;
  check(!activations.take(7, 1'000'000), "activating without being allowed");
  activations.allow(7, 1'000'000);
  check(!activations.take(8, 1'000'000), "another program activating");
  check(activations.take(7, 2'000'000), "activating once allowed");
  check(!activations.take(7, 2'000'000), "activating a second time");

  activations.allow(7, 1'000'000);
  check(!activations.take(7, 1'000'000 + Activations::kLifetime), "activating once it has lapsed");
  check(!activations.take(7, 1'000'000), "a lapsed allowance tried is used up");
}

// Allowing again restarts the lifetime rather than adding a second use.
void testAgain() {
  Activations activations;
  activations.allow(7, 1'000'000);
  activations.allow(7, 1'000'000 + Activations::kLifetime - 1);
  check(activations.take(7, 1'000'000 + Activations::kLifetime + 1),
        "activating within the lifetime of the later allowance");
  check(!activations.take(7, 1'000'000 + Activations::kLifetime + 1),
        "allowing twice gives one activation");
}

// What is held is bounded: the oldest allowance goes first.
void testBounded() {
  Activations activations;
  for (uint64_t session = 1; session <= Activations::kMaximum + 1; ++session) {
    activations.allow(session, 1'000'000);
  }
  check(!activations.take(1, 1'000'000), "the oldest of too many allowances is forgotten");
  check(activations.take(2, 1'000'000), "the next oldest is kept");
  check(activations.take(Activations::kMaximum + 1, 1'000'000), "the newest is kept");
}
} // namespace

int main() {
  testOnce();
  testAgain();
  testBounded();
  if (failures) {
    fprintf(stderr, "%d window activation checks failed.\n", failures);
    return 1;
  }
  return 0;
}
