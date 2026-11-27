/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system call fuzzer
 *   Desktop Fuzzer
 **********************************************************/
#pragma once
#include <stdint.h>

namespace desktop::fuzz {

// Makes `calls` random system calls on each of `threads` threads, the calls of thread t drawn from
// a generator seeded with `seed` and t. 0, or 3 once a call is answered kUnexpected. See calls.cpp.
int fuzzCalls(uint64_t seed, uint64_t calls, unsigned threads, bool verbose);
} // namespace desktop::fuzz
