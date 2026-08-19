/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel heap support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

#include <cstddef>

namespace desktop::kernel {

constexpr size_t kHeapClassCount = 20;
constexpr size_t kHeapMagazineCapacity = 16;
constexpr size_t kHeapMagazineBatch = 8;

struct HeapMagazine {
  void *entries[kHeapMagazineCapacity];
  unsigned count;
};

#ifdef DBG
void heapSelfTest();
#endif

} // namespace desktop::kernel
