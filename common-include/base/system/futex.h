/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Futex system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Waits while the word at address equals expected. The check and wait registration close
// the race with a concurrent wake; a mismatched value returns kNotReady.
// Shared mappings of the same word use the same wait queue across processes.
// Timeout is in microseconds: -1 waits indefinitely, zero checks without waiting,
// and values below -1 are kInvalid. Expiration returns kTimedOut. Wakeups can be
// spurious, so callers must recheck their condition.
SystemCall SystemCallError futexWait(int *address, int expected, int64_t timeout);

// Wakes up to `count` threads parked on the word, and says nothing about how many there were: a
// waker holds the lock rather than the waiters, and how many were waiting is not a question it can
// act on. Waking nobody is success.
SystemCall SystemCallError futexWake(int *address, size_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
