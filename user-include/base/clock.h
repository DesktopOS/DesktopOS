/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monotonic clock and deadlines
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/time.h>
#include <chrono>
#include <stdint.h>

// Every wait in the system calls ends at a deadline: an absolute reading of the monotonic clock, in
// nanoseconds (see time.h). These give that clock a std::chrono type, so a deadline cannot be
// mistaken for a duration and a duration carries its unit.
namespace desktop::base {

// The monotonic clock: time since boot, not counting time asleep.
struct MonotonicClock {
  using rep = int64_t;
  using period = std::nano;
  using duration = std::chrono::nanoseconds;
  using time_point = std::chrono::time_point<MonotonicClock>;
  static constexpr bool is_steady = true;

  // Fails only for a clock that does not exist or a pointer that cannot be written, neither of
  // which happens here.
  static time_point now() {
    uint64_t nanoseconds = 0;
    (void)clockGet(Clock::kMonotonic, &nanoseconds);
    return time_point(duration(static_cast<rep>(nanoseconds)));
  }
};

using Deadline = MonotonicClock::time_point;

// A deadline that never passes.
inline constexpr Deadline kForever = Deadline::max();

// The deadline `delay` from now. A delay too long to represent is kForever.
inline Deadline deadlineAfter(std::chrono::nanoseconds delay) {
  auto now = MonotonicClock::now();
  if (delay > kForever - now) {
    return kForever;
  }

  return now + delay;
}

// The deadline as a system call takes it: kDeadlineNever for kForever, and zero, which has already
// passed, for one before boot.
constexpr uint64_t systemDeadline(Deadline deadline) {
  if (deadline == kForever) {
    return kDeadlineNever;
  }

  auto since = deadline.time_since_epoch().count();
  return (since < 0) ? 0 : static_cast<uint64_t>(since);
}
} // namespace desktop::base
