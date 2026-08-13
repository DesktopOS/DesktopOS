/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stdint.h>

// Clock identifiers for clockGet. These match mlibc's <abi-bits/clockid_t.h> for the two clocks
// that exist; a program reaches them as CLOCK_REALTIME and CLOCK_MONOTONIC.
enum SystemCallClock { kSystemCallClockRealtime = 0, kSystemCallClockMonotonic = 1 };

namespace desktop::base {

// Reads a clock. The whole seconds and the nanoseconds within the second are written through the
// two out pointers.
SystemCall SystemCallError clockGet(long clock, uint64_t *seconds, uint64_t *nanoseconds);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
