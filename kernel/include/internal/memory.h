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

namespace Desktop::Kernel {
constexpr unsigned PageSize = 0x1000;

//
// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Only boot uses these, to cover
// physical memory before there is an allocator to build real tables with.
//
constexpr uint64_t LargePageSize = 0x40000000;

void *AllocatePool(size_t size, MemoryPermissions permissions);
void CommitPages(void *start, size_t size, MemoryPermissions permissions);
void DecommitPages(void *address, size_t size);
void FreeReservation(void *address, size_t size);
void ProtectPages(void *start, size_t size, MemoryPermissions permissions);
void *ReserveMapping(size_t size);
} // namespace Desktop::Kernel
