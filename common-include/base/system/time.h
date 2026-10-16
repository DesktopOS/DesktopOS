/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

// In desktop rather than desktop::base, like Handle: both sides of a call use it, and the generated
// kernel handlers in desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// The clocks clockGet reads. The values match mlibc's <abi-bits/clockid_t.h> for the two clocks
// that exist, so the C library passes a program's CLOCK_REALTIME or CLOCK_MONOTONIC straight
// through.
enum class Clock : uint32_t {
  // Time since the epoch, which clockSet changes.
  kRealtime = 0,

  // Time since boot, not counting time asleep. Never set, so durations and deadlines use it.
  kMonotonic = 1,
};

// Every call that waits takes a deadline: a reading of the monotonic clock, in nanoseconds, after
// which it stops waiting and returns kTimedOut. A deadline that has already passed, zero included,
// asks for an answer without waiting, and that answer is kTimedOut too when there is nothing to
// take. A deadline is never answered early; the kernel's timers count microseconds, so one may be
// answered up to a microsecond late, as well as however long the waiter then takes to run.
//
// Absolute rather than a timeout so a caller waiting in a loop, as for a spurious wakeup or a
// packet it did not want, waits again with the same value rather than working out what remains.
// <base/clock.h> gives C++ callers a std::chrono clock for it.
//
// kDeadlineNever never passes: the wait lasts until it is satisfied.
inline constexpr uint64_t kDeadlineNever = UINT64_MAX;
} // namespace desktop

namespace desktop::base {

// Reads a clock, in nanoseconds: since the epoch for kRealtime, since boot for kMonotonic. The
// clocks advance a microsecond at a time. A value that names no Clock returns kInvalid.
SystemCall SystemCallError clockGet(Clock clock, uint64_t *nanoseconds);

// Sets the real-time clock to `nanoseconds` since the epoch, at microsecond precision. The
// monotonic clock and every timer are unaffected. The machine's battery-backed clock is not
// written, so the next boot starts from it again.
//
// Returns kAccessDenied without SystemRights::kSetClock.
SystemCall SystemCallError clockSet(SystemHandle system, uint64_t nanoseconds);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/time.calls.h>
