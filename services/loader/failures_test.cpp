/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service failure accounting tests
 *   Desktop Loader
 **********************************************************/
#include "failures.h"

#include <cstdio>

using desktop::loader::Failures;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  // Failing as fast as it is started: given up on at the limit, and each restart waits longer.
  {
    Failures recorded;
    std::chrono::nanoseconds now = 10s;
    for (size_t failure = 1; failure < Failures::kLimit; ++failure) {
      expect(recorded.record(now), "A service was given up on before the limit.");
      expect(recorded.delay() == Failures::kFirstDelay * (size_t{1} << (failure - 1)),
             "A restart did not wait twice as long as the one before.");
      now += recorded.delay();
    }

    expect(!recorded.record(now), "A service failing at the limit was started again.");
    expect(recorded.givenUp(), "A service failing at the limit was not given up on.");

    // Given up on for good, however long it has been.
    expect(!recorded.record(now + 1h), "A service was started again after it was given up on.");
  }

  // Failures further apart than the window never add up to the limit, and the delay starts over.
  {
    Failures recorded;
    std::chrono::nanoseconds now = 0s;
    for (size_t failure = 0; failure < 3 * Failures::kLimit; ++failure) {
      expect(recorded.record(now), "A service failing now and then was given up on.");
      expect(recorded.delay() == Failures::kFirstDelay,
             "A failure long after the last waited as though they were together.");
      now += Failures::kWindow;
    }
  }

  // Only those still within the window count.
  {
    Failures recorded;
    for (size_t failure = 1; failure < Failures::kLimit; ++failure) {
      recorded.record(std::chrono::seconds(failure));
    }

    expect(recorded.record(Failures::kWindow + 1s),
           "A failure that left the window still counted toward the limit.");
  }

  if (!failures) {
    std::printf("Service failure accounting passed.\n");
  }
  return failures ? 1 : 0;
}
