/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Random number system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/system/time.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Fills `buffer` with `length` bytes from the kernel's generator, once it has been seeded. See
// kernel/random.md for what seeds it.
//
// The deadline (see time.h) applies only to waiting for the seed: an unseeded generator answers
// kTimedOut once it passes, at once for a deadline already passed, and kInterrupted when a wait
// with no deadline is abandoned because the thread is ending. Once seeded the call never fails for
// want of randomness, and a buffer that cannot be written is kFault, possibly after part of it was
// filled.
SystemCall SystemCallError randomRead(void *buffer, size_t length, uint64_t deadline);

// Mixes `length` bytes from a hardware source into the generator and credits every bit of them
// towards seeding it. Requires kSeedRandom on system: an unprivileged caller's bytes cannot make
// the output predictable, but crediting them could make the generator report itself seeded early.
SystemCall SystemCallError randomAdd(SystemHandle system, const void *buffer, size_t length);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/random.calls.h>
