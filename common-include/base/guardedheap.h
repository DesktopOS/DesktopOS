/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guarded heap, as the crash reporter reads it
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stdint.h>

// See library/guarded-allocation.md.
namespace desktop {

// The label on the reservation sampled allocations come from.
inline constexpr char kGuardedHeapLabel[] = "guarded-heap";

// What the first page of that reservation holds. A crash reporter finds the rest of what it needs
// from here, in the crashed process's memory. Both are built from one tree, so neither checks the
// other's layout.
struct GuardedHeapHeader {
  // Identifies a header that has been filled in.
  static constexpr uint64_t kMagic = 0x4755415244454450; // "GUARDEDP"

  uint64_t magic;

  // The allocator's gwp_asan::AllocatorState, and the array of gwp_asan::AllocationMetadata for its
  // slots.
  uint64_t state;
  uint64_t metadata;
  uint64_t slots;
};
} // namespace desktop
