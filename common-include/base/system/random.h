/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Random number system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Fills `buffer` with `length` bytes from the kernel's generator, once it has been seeded. See
// kernel/random.md for what seeds it.
//
// The timeout is in microseconds and applies only to waiting for the seed: -1 waits indefinitely
// and zero does not wait. An unseeded generator answers kNotReady without waiting and kTimedOut
// after one; a wait abandoned because the thread is ending is kInterrupted. Once seeded the call
// never fails for want of randomness, and a buffer that cannot be written is kAccess, possibly
// after part of it was filled.
SystemCall SystemCallError randomRead(void *buffer, size_t length, int64_t timeout);

// Mixes `length` bytes from a hardware source into the generator and credits every bit of them
// towards seeding it. Requires kSeedRandom on system: an unprivileged caller's bytes cannot make
// the output predictable, but crediting them could make the generator report itself seeded early.
SystemCall SystemCallError randomAdd(SystemHandle system, const void *buffer, size_t length);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/random.calls.h>
