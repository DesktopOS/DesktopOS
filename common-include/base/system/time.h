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
} // namespace desktop

namespace desktop::base {

// Reads a clock. The whole seconds and the nanoseconds within the second are written through the
// two out pointers. A value that names no Clock returns kInvalid.
SystemCall SystemCallError clockGet(Clock clock, uint64_t *seconds, uint64_t *nanoseconds);

// Sets the real-time clock to `seconds` and `nanoseconds` since the epoch, at microsecond
// precision. The monotonic clock and every timer are unaffected. The machine's battery-backed clock
// is not written, so the next boot starts from it again.
//
// Returns kAccess without SystemRights::kSetClock, and kInvalid for nanoseconds past the second.
SystemCall SystemCallError clockSet(SystemHandle system, uint64_t seconds, uint64_t nanoseconds);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/time.calls.h>
