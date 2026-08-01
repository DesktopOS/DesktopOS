/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <muon/memory.h>
#include <muon/types.h>

namespace desktop::kernel {
constexpr unsigned kPageSize = 0x1000;

//
// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Only boot uses these, to cover
// physical memory before there is an allocator to build real tables with.
//
constexpr uint64_t kLargePageSize = 0x40000000;

void *allocatePool(size_t size, MemoryPermissions permissions);
void commitPages(void *start, size_t size, MemoryPermissions permissions);
void decommitPages(void *address, size_t size);
void freeReservation(void *address, size_t size);
void protectPages(void *start, size_t size, MemoryPermissions permissions);
void *reserveMapping(size_t size);
} // namespace desktop::kernel
