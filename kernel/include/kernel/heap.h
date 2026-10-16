/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel heap support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

#include <cstddef>
#include <cstdint>

namespace desktop::kernel {

constexpr size_t kHeapClassCount = 20;
constexpr size_t kHeapMagazineCapacity = 16;
constexpr size_t kHeapMagazineBatch = 8;

struct HeapMagazine {
  void *entries[kHeapMagazineCapacity];
  unsigned count;
};

// Bytes of live heap allocations, as their size class rounds them; an allocation too large for a
// class counts as the size requested. The difference from the heap's committed pages is slab slack,
// allocation headers, and objects cached in processor magazines.
uint64_t heapBytesInUse();

#ifdef DBG
void heapSelfTest();
#endif

} // namespace desktop::kernel
