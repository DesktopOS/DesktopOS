/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/memory.h>
#include <desktop/types.h>

namespace desktop::kernel {
constexpr unsigned kPageSize = 0x1000;

//
// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Boot uses these to cover physical
// memory before there is an allocator to build real tables with, and the
// direct map below is built entirely out of them.
//
constexpr uint64_t kLargePageSize = 0x40000000;

//
// The direct map. Every byte of physical RAM is permanently readable and
// writable at kDirectMapBase plus its physical address, so reaching physical
// memory costs an addition rather than a temporary mapping.
//
// It occupies level 4 entry 510 -- the slot the per-processor hyperspace
// window used to hold -- which is 512 GB of address space, laid out with 1 GB
// pages. The mappings are global and no-execute, and they outlive every
// address space switch.
//
// Only the part of it that covers real memory is present; see
// initializeDirectMap. Nothing may ask for a virtual address here without
// having got the physical address from the page database first, because the
// map deliberately does not distinguish RAM from the holes inside it.
//
constexpr uintptr_t kDirectMapBase = 0xffffff0000000000;

inline void *physicalAddressToVirtual(physaddr_t address) {
  return reinterpret_cast<void *>(kDirectMapBase + address);
}

void *allocatePool(size_t size, MemoryPermissions permissions);
void commitPages(void *start, size_t size, MemoryPermissions permissions);
void decommitPages(void *address, size_t size);
void freeReservation(void *address, size_t size);
void protectPages(void *start, size_t size, MemoryPermissions permissions);
void *reserveMapping(size_t size);
} // namespace desktop::kernel
