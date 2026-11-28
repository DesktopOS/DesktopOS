/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Random number generator
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// The kernel's random number generator. See kernel/random.md.
namespace desktop::kernel {

// Seeds the generator from the processor's random instruction, if any, and the clocks. Called after
// initializeMemory and before the first process is built, since AT_RANDOM is filled from it.
void initializeRandom();

// Mixes `length` bytes into the key. `creditedBits` is how much of it the caller vouches is
// unpredictable; the generator reports itself seeded once 256 credited bits have been added.
// Passive or dispatch level.
void randomAdd(const void *data, size_t length, size_t creditedBits);

// Whether 256 credited bits have been added.
bool randomSeeded();

// Waits until randomSeeded(). The timeout is in microseconds: zero checks without waiting, -1 waits
// indefinitely. False if the timeout expired or the wait was aborted.
bool randomWaitSeeded(int64_t timeout);

// Fills `buffer` whether or not the generator is seeded. Output before seeding is only as
// unpredictable as the clocks that went in. Passive or dispatch level.
void randomRead(void *buffer, size_t length);

// The ChaCha20 block function, RFC 8439 section 2.3: 64 bytes of keystream from a 32-byte key, a
// block counter and a 12-byte nonce. Reads and writes only its arguments, so boot can use it before
// the generator exists (kernel/kernel/layout.cpp).
void chachaBlock(const uint8_t *key, uint32_t counter, const uint8_t *nonce, uint8_t *out);

// Replaces the stack protector's canary with a value from the generator. Only the boot path calls
// it, once the generator has every seed boot has, from a function that never returns: a frame that
// was entered before and returned after would hold the old value and fail its check.
void seedStackGuard();

#ifdef DBG
void randomSelfTest();
#endif
} // namespace desktop::kernel
