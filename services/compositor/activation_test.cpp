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

// An allowance can say whose stack the window opened by it goes in, until it is used or lapses.
void testTab() {
  Activations activations;
  activations.allow(7, 1'000'000, 3);
  check(activations.tabOf(7, 2'000'000) == 3 && activations.tabOf(8, 2'000'000) == 0,
        "a window opened by an allowance is a tab of the window it names");
  check(activations.tabOf(7, 1'000'000 + Activations::kLifetime) == 0, "but not once it lapses");
  check(activations.take(7, 2'000'000) && activations.tabOf(7, 2'000'000) == 0,
        "nor once it is used");
  activations.allow(7, 1'000'000, 3);
  activations.allow(7, 1'000'000);
  check(activations.tabOf(7, 1'000'000) == 0, "and one without it replaces it");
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

// A new window takes the focus for the desktop, for the program with the focus and what it
// launched, and once for a program allowed to come forward; any other's opens without it.
void testFocusOnOpening() {
  Activations activations;
  const uint64_t shell[] = {3, 1};
  check(activations.takesFocus({.session = 9, .desktop = true}, 0, 1'000'000),
        "the desktop's window taking the focus while nothing has it");
  check(activations.takesFocus({.session = 7}, 7, 1'000'000),
        "a window of the program with the focus taking it");
  check(activations.takesFocus({.session = 8, .launchers = shell}, 3, 1'000'000),
        "a window of a program the focused one launched taking it");
  check(activations.takesFocus({.session = 8, .launchers = shell}, 1, 1'000'000),
        "a window of a program the focused one launched through another taking it");
  check(!activations.takesFocus({.session = 8, .launchers = shell}, 5, 1'000'000),
        "a window of a program another launched taking it");
  check(!activations.takesFocus({.session = 8}, 0, 1'000'000),
        "a window taking the focus while nothing has it");

  activations.allow(8, 1'000'000);
  check(activations.takesFocus({.session = 8}, 5, 2'000'000),
        "the first window of a program allowed to come forward taking it");
  check(!activations.takesFocus({.session = 8}, 5, 2'000'000),
        "its second window taking it while another program has it");
}

// A program counts as in use while it has the focus and for the lifetime after it left.
void testInUse() {
  Activations activations;
  check(activations.inUse(4, 4, 1'000'000), "the program with the focus in use");
  check(!activations.inUse(4, 5, 1'000'000), "a program that never had it in use");
  activations.left(4, 1'000'000);
  check(activations.inUse(4, 5, 1'000'000 + Activations::kLifetime - 1),
        "a program in use just after the focus left it");
  check(!activations.inUse(4, 5, 1'000'000 + Activations::kLifetime),
        "a program in use once the lifetime has passed");
  check(!activations.inUse(0, 0, 1'000'000), "no program in use while nothing has the focus");
}

// A window that opened without the focus comes forward if its program is allowed soon after.
void testWaiting() {
  Activations activations;
  activations.waiting(6, 40, 1'000'000);
  check(activations.waitingFor(5, 1'000'000) == 0, "another program's window waiting");
  check(activations.waitingFor(6, 2'000'000) == 40, "the window waiting for its program");
  check(activations.waitingFor(6, 2'000'000) == 0, "a waiting window brought forward twice");

  activations.waiting(6, 41, 1'000'000);
  check(activations.waitingFor(6, 1'000'000 + Activations::kLifetime) == 0,
        "a window waiting past the lifetime");
  activations.waiting(6, 42, 1'000'000);
  activations.settled(42);
  check(activations.waitingFor(6, 1'000'000) == 0, "a settled window waiting");
}
} // namespace

int main() {
  testOnce();
  testAgain();
  testTab();
  testBounded();
  testFocusOnOpening();
  testInUse();
  testWaiting();
  if (failures) {
    fprintf(stderr, "%d window activation checks failed.\n", failures);
    return 1;
  }
  return 0;
}
