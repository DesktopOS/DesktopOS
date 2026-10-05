/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

// Clock identifiers for clockGet. These match mlibc's <abi-bits/clockid_t.h> for the two clocks
// that exist; a program reaches them as CLOCK_REALTIME and CLOCK_MONOTONIC.
enum SystemCallClock { kSystemCallClockRealtime = 0, kSystemCallClockMonotonic = 1 };

namespace desktop::base {

// Reads a clock. The whole seconds and the nanoseconds within the second are written through the
// two out pointers.
SystemCall SystemCallError clockGet(long clock, uint64_t *seconds, uint64_t *nanoseconds);

// Sets the real-time clock to `seconds` and `nanoseconds` since the epoch, at microsecond
// precision. The monotonic clock and every timer are unaffected. The machine's battery-backed clock
// is not written, so the next boot starts from it again.
//
// Returns kAccess without SystemRights::kSetClock, and kInvalid for nanoseconds past the second.
SystemCall SystemCallError clockSet(SystemHandle system, uint64_t seconds, uint64_t nanoseconds);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
