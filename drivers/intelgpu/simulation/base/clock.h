/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Simulated time for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <chrono>
#include <cstdint>

// Stands in for the base library's clock on the build machine: time passes only as a test's
// coroutines sleep and its registers are polled, so a second of a display's delays takes no time.
namespace desktop::base {

struct MonotonicClock {
  using rep = int64_t;
  using period = std::nano;
  using duration = std::chrono::nanoseconds;
  using time_point = std::chrono::time_point<MonotonicClock>;
  static constexpr bool is_steady = true;

  // Each look at the clock moves it on a little, so a loop that watches it ends.
  static time_point now() {
    advance(std::chrono::nanoseconds(200));
    return peek();
  }
  static time_point peek() { return time_point(elapsed_); }
  static void advance(duration time) { elapsed_ += time; }

private:
  static inline duration elapsed_ = std::chrono::hours(1);
};
} // namespace desktop::base
