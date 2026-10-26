/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Trusted path input tests
 *   Desktop Core Program
 **********************************************************/
#include "trusted.h"

#include <stdio.h>

namespace {

using desktop::compositor::TrustedInput;

constexpr uint16_t kEnter = 42;
constexpr uint16_t kSpace = 43;
constexpr uint16_t kLeftButton = 1;

constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;
constexpr uint8_t kRepeat = 2;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// Nothing reaches a window that has not been drawn, or that has been on screen for less than the
// delay; then a press does, with its repeats and release.
void testDelay() {
  TrustedInput input;
  check(!input.passKey(kEnter, kPress, 1'000'000), "a key before the window is drawn");
  input.shown(1'000'000);
  check(!input.passKey(kEnter, kPress, 1'000'000), "a key as the window is drawn");
  check(!input.passButton(kLeftButton, kPress, 1'000'000 + TrustedInput::kDelay - 1),
        "a press just inside the delay");
  check(input.passButton(kLeftButton, kPress, 1'000'000 + TrustedInput::kDelay),
        "a press once the delay has passed");
  check(input.passButton(kLeftButton, kRelease, 1'600'000), "its release");

  // Drawing again does not restart the delay.
  input.shown(5'000'000);
  check(input.passKey(kSpace, kPress, 2'000'000), "a key after a second shown()");
  check(input.passKey(kSpace, kRepeat, 2'100'000), "its repeat");
  check(input.passKey(kSpace, kRelease, 2'200'000), "its release");
  check(!input.passKey(kSpace, kRelease, 2'300'000), "a second release");
}

// A key held as the window appears neither repeats into it nor releases into it, and a press kept
// by the delay keeps its release too.
void testHeldBefore() {
  TrustedInput input;
  input.shown(0);
  check(!input.passKey(kEnter, kPress, 100'000), "a press inside the delay");
  check(!input.passKey(kEnter, kRepeat, 700'000), "its repeat after the delay");
  check(!input.passKey(kEnter, kRelease, 800'000), "its release after the delay");
  check(!input.passButton(kLeftButton, kRelease, 900'000), "a release whose press went elsewhere");
  check(input.passKey(kEnter, kPress, 900'000), "a fresh press of the same key");
  check(input.passKey(kEnter, kRelease, 950'000), "and its release");
}
} // namespace

int main() {
  testDelay();
  testHeldBefore();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("trusted path input: ok\n");
  return 0;
}
