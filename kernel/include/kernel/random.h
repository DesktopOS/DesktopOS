/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Random number generator
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// The kernel's one random number generator. See kernel/random.md.
namespace desktop::kernel {

// Seeds the generator from the processor's instruction, if it has one, and from the clocks. After
// initializeMemory, and before the first process is built: AT_RANDOM is filled from here.
void initializeRandom();

// Mixes `length` bytes into the generator's key. `creditedBits` is how much of that the caller
// vouches is unpredictable; the generator reports itself seeded once 256 credited bits have
// arrived. Passive or dispatch level.
void randomAdd(const void *data, size_t length, size_t creditedBits);

// Whether 256 credited bits have been added.
bool randomSeeded();

// Waits until randomSeeded(). The timeout is microseconds, zero to ask without waiting and -1 to
// wait for as long as it takes. False when the timeout expired or the wait was aborted.
bool randomWaitSeeded(int64_t timeout);

// Fills `buffer` from the generator whether or not it is seeded. What comes out before seeding is
// only as unpredictable as what went in, which is the clocks. Passive or dispatch level.
void randomRead(void *buffer, size_t length);

#ifdef DBG
void randomSelfTest();
#endif
} // namespace desktop::kernel
