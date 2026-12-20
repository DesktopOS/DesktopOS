/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Blocks in a guest's page tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/pte.h>
#include <kernel/memory.h>
#include <kernel/user_tables.h>

// A block is a 2 MB page of a guest's memory: one entry at level 2 of its tables where there would
// be a table of 512 pages. Only a guest's tables hold them. See kernel/guests.md#large-pages.
//
// An entry is all or nothing, so what changes one page of a block takes the whole entry away, and
// the pages it did not concern are mapped again as the guest next touches them. Splitting it into a
// table instead would allocate, which neither taking a page back for want of memory nor unmapping
// may need to.
//
// Like the rest of an address space's entries, under its region lock.

namespace desktop::kernel {

constexpr size_t kBlockPages = kMediumPageSize / kPageSize;

// Whether guests' memory of a cache type may be mapped in blocks: the processor can, the cache type
// has an encoding in one, and the boot option guestlarge=0 does not say otherwise. Settled before
// the first guest.
bool guestBlocksSupported(MemoryCache cache);

// Maps the block of `physical` at `address`, both aligned to its size, building any missing tables
// above it. There must be no table of pages there, nor a block.
PageTableChange mapGuestBlock(const UserTables &tables, uintptr_t address, physaddr_t physical,
                              MemoryPermissions permissions, MemoryCache cache);

// The entry mapping the block `address` is in, or null if none does.
Pte *findGuestBlock(const UserTables &tables, uintptr_t address);

// Unmaps the pages of the 2 MB at `address` and frees the table that held them, for a block to take
// their place.
PageRelease unmapBlockPages(UserTables &tables, uintptr_t address);

// Unmaps every block that has a page in [address, address + size), whole. Returns what that
// unmapped, which is more than the range where one reaches outside it.
PageRelease dropGuestBlocks(UserTables &tables, uintptr_t address, size_t size);

// Unmaps every block that maps one of `count` pages from `address` to its frame in `frames`, zero
// for a page to leave, as unmapUserPagesIf does pages mapped one by one.
PageRelease dropGuestBlocksIf(UserTables &tables, uintptr_t address, const physaddr_t *frames,
                              size_t count);
} // namespace desktop::kernel
