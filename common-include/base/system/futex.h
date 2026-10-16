/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Futex system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <base/system/time.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Waits while the word at address equals expected. The check and wait registration close
// the race with a concurrent wake; a mismatched value returns kNotReady.
// Shared mappings of the same word use the same wait queue across processes.
// Waits until `deadline` (see time.h), returning kTimedOut once it passes; a deadline already
// passed checks the word without waiting. Wakeups can be spurious, so callers recheck their
// condition and wait again with the same deadline.
SystemCall SystemCallError futexWait(int *address, int expected, uint64_t deadline);

// Wakes up to `count` threads waiting on the word. Does not report how many there were, since the
// waker cannot act on it. Waking nobody succeeds.
SystemCall SystemCallError futexWake(int *address, size_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/futex.calls.h>
