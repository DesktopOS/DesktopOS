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

// In desktop rather than desktop::base, where the kernel's handler would not find it.
namespace desktop {

// futexWait's owner for a word that is not a lock's, or whose lock's owner is not known. No thread
// has it as its ID.
inline constexpr uint64_t kNoFutexOwner = 0;
} // namespace desktop

namespace desktop::base {

// Waits while the word at address equals expected. The check and wait registration close
// the race with a concurrent wake; a mismatched value returns kNotReady.
// Shared mappings of the same word use the same wait queue across processes.
// Waits until `deadline` (see time.h), returning kTimedOut once it passes; a deadline already
// passed checks the word without waiting. Wakeups can be spurious, so callers recheck their
// condition and wait again with the same deadline.
//
// `owner` is the ID (ObjectInfo::id) of the thread holding the lock the word belongs to, or
// kNoFutexOwner. While the caller waits, that thread runs at the caller's level if its own is
// lower, so threads at levels between the two cannot keep it from releasing the lock. What the
// owner in turn waits for this way is raised too. See kernel/scheduling.md#lock-owners. The owner
// is a thread of the calling process: an ID that names none is ignored, since the owner may have
// released the lock and ended.
SystemCall SystemCallError futexWait(int *address, int expected, uint64_t deadline, uint64_t owner);

// Wakes up to `count` threads waiting on the word. Does not report how many there were, since the
// waker cannot act on it. Waking nobody succeeds.
SystemCall SystemCallError futexWake(int *address, size_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/futex.calls.h>
