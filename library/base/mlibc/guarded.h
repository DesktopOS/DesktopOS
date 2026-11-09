/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sampled allocations from guard-paged memory
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include "gwp_asan/guarded_pool_allocator.h"

// GWP-ASan, which gives a sample of allocations a page of their own between inaccessible pages, so
// a use after free or an overflow of one faults where it happens. See
// library/guarded-allocation.md.
namespace desktop::base {

// Hidden, so that the C library's allocator reaches these directly rather than through the GOT.
__attribute__((visibility("hidden"))) extern gwp_asan::GuardedPoolAllocator GuardedHeap;

// Whether sampling has started. Allocations can come before there is a thread control block, which
// shouldSample reads, so this is tested first. Its cost is the one branch, so it does not need to
// be atomic: it changes once, on the only thread there is.
__attribute__((visibility("hidden"))) extern bool GuardedHeapStarted;
} // namespace desktop::base

// Starts sampling. Called by a dynamically linked program's startup once its thread control block
// exists. `environment` is the program's, for GWP_ASAN_OPTIONS, since getenv is not usable that
// early.
extern "C" void __desktop_guardedHeapStart(char **environment);
