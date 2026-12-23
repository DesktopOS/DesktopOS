/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <arch/pte.h>
#include <array>
#include <atomic>
#include <bitset>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>
#include <kernel/spinlock.h>
#include <span>

namespace desktop {
struct SystemRegionInfo;
struct SystemPoolInfo;
} // namespace desktop

namespace desktop::kernel {

// The buddy allocator's largest order (4 MB). Orders run from zero to this inclusive, so there is
// one more free list than this number.
constexpr unsigned kMaxOrder = kMaxAllocationOrder;
constexpr unsigned kOrderCount = kMaxOrder + 1;

constexpr uint32_t pagesInOrder(unsigned order) { return uint32_t{1} << order; }
constexpr uint64_t bytesInOrder(unsigned order) { return uint64_t{kPageSize} << order; }

// A page's state, in two bytes.
//
// `order` is only meaningful on the first page of a block, free or allocated. That lets freePage
// take just an address: the block's size is recorded at that address.
//
// The state makes the buddy test exact: merging asks whether the block at the buddy's address is
// free and of the same order, both answered by the two bytes at a known index.
enum class PageState : uint8_t {
  // Memory withheld permanently for the kernel's own use: its image, the page database, the boot
  // archive, the kept log, firmware reservations. Freeing one is a bug and panics, and no physical
  // pageset a program asks for may cover one.
  kReserved,

  // Memory withheld permanently and published as a device: the RAM disks the loader placed. Like a
  // hole in the memory map, a holder of physical-memory may map it, which is how the Device Manager
  // hands a RAM disk to its driver. Freeing one panics as for kReserved.
  kDevice,

  // Usable memory not yet published to the allocator. Only exists between initializePageDatabase
  // and publishFreePages, which makes markPageRangeInUse's precondition an exact check.
  kAvailable,

  // The first page of a free block of 2^order pages. Its first eight bytes are a FreeBlockLink.
  kFree,

  // The first page of an allocated block of 2^order pages.
  kInUse,

  // A single page in a processor's magazine, allocated to the allocator itself. Distinct from
  // kInUse so a double free is still caught rather than cached twice and given to two callers.
  kMagazine,

  // A page inside a block other than the first. Never a merge candidate, which is why block tails
  // are rewritten on both split and merge.
  kTail,
};

struct PageInfo {
  uint8_t order;
  PageState state;
};

static_assert(sizeof(PageInfo) == 2);

// Index of no block. A region cannot exceed 2^32 pages (the direct map ends at 512 GB), so indices
// fit in 32 bits with room for the sentinel.
constexpr uint32_t kNoBlock = 0xffffffff;

// Free list links, stored in the first eight bytes of each free block's first page and accessed
// through the direct map. Free memory has nothing to preserve, and storing the links there keeps
// PageInfo at two bytes; an eight-byte side table per page would cost four times as much.
//
// Doubly linked because merging removes a buddy from the middle of a list.
//
// Indices are relative to the region's first page rather than absolute frame numbers, so they fit
// in 32 bits wherever the region is.
struct FreeBlockLink {
  uint32_t next;
  uint32_t previous;
};

static_assert(sizeof(FreeBlockLink) <= kPageSize);

// One contiguous run of usable physical memory and the allocator's state for it.
//
// There is one per firmware-described range, split where that makes lookups cheap: at 4 GB, so a
// limited request selects a region; and at the end of the direct map, since pages it cannot reach
// cannot be zeroed. Neither split affects coalescing, since both boundaries are aligned far beyond
// the largest block.
//
// Regions never overlap, so blocks never span two, and buddy searches stop at the region's edges.
struct MemoryRegion {
  physaddr_t base;
  uint64_t basePfn;
  uint32_t pages;

  // The page database, in the direct map. Carved from a region, not necessarily this one: a region
  // too small to hold its own borrows room from the largest.
  PageInfo *info;
  physaddr_t metadataBase;
  uint32_t metadataPages;

  // Head of each order's free list, and its length. The count is maintained rather than computed,
  // since the statistics and self test use it and walking a list under the allocator lock would be
  // wasteful.
  uint32_t freeList[kOrderCount];
  uint32_t freeBlocks[kOrderCount];

  uint32_t freePages;
  uint32_t reservedPages;
};

// Every range a machine may describe, doubled because the 4 GB split can divide each in two.
constexpr size_t kMaxRegions = 2 * boot::kMaxMemoryRanges;

extern MemoryRegion Regions[kMaxRegions];
extern size_t RegionCount;

// The region containing an address, or null for a hole or beyond the end of memory. Lock free: the
// region table is written once in initializePageDatabase and only read afterwards.
MemoryRegion *findRegion(physaddr_t address);
PageInfo *getPageInfo(physaddr_t address);

// Pages a system call about to run would have reclaimed first; see makeRoom.
uint64_t roomWanted();

// Publishes every page boot did not claim to the allocator and reports totals. Called once from
// initializeMemory, before anything allocates.
void publishFreePages();

// Wakes the reclaim sweep if it is waiting and memory has run short, by a deferred call, so the
// allocator can call it under any of its callers' locks. Defined in reclaim.cpp.
void wakeReclaimIfShort();
void dumpPhysicalMemory();

// Fills `into` with region descriptions for the system call and returns how many were written.
//
// The only reader of region state, so the debug print above and the system call cannot disagree.
// Uses the system call's struct directly, as Process::list does, to avoid a second struct to keep
// in sync.
size_t regionInfo(desktop::SystemRegionInfo *into, size_t count);

// Pages held in processor magazines: taken from the allocator but not handed out, so the free count
// is understated by this much.
uint64_t magazinePageCount();

// A file with pages in the cache, as reclaimPages orders them.
struct CachedFile {
  uint64_t pages;
  Pageset *pageset;
};

// Microseconds of the monotonic clock, or zero before the sweep starts, since the self tests that
// boot runs before the clock is calibrated use pagesets too.
uint64_t sweepClock();

// Counts a file page dropped to make room, and remembers it for a while.
void countDrop(const Pageset &pageset, size_t index);

// Whether a file page about to be read was dropped within the last 10 s, so while it was in use.
// Lock free, since both callers hold the pageset's lock. The first counts a program's wait for one,
// and the second forgets the page as it arrives.
void countRefetch(const Pageset &pageset, size_t index);
bool takeDropped(const Pageset &pageset, size_t index);

// The most pages to leave each of `files`, which are sorted by the pages they hold, most first, so
// that taking what each holds beyond it frees `wanted`. The files holding the most are brought
// level with the next before that gives up any.
uint64_t cacheLevel(std::span<const CachedFile> files, uint64_t wanted);

#ifdef DBG
void physicalSelfTest();
void poolSelfTest();
void rangeAllocatorSelfTest();
void slotTableSelfTest();
void pagesetSelfTest();
void pagerSelfTest();
void compressSelfTest();
void reclaimSelfTest();

// Unlike the others, this runs on a thread rather than the boot stack: a reserve region belongs to
// the thread that opened it, and there is no thread to charge until the scheduler has started.
// reclaimThread runs it before its first sweep.
void memoryReserveSelfTest();

// So does this, which needs a process and the clock.
void pagesInUseSelfTest();
#endif

// The pool's largest block is the whole pool, so its orders go higher than the physical
// allocator's.
constexpr unsigned kPoolMaxOrder = 18;
constexpr unsigned kPoolOrderCount = kPoolMaxOrder + 1;

// The alignment a reservation or allocation asked for, as a placement uses it: zero means a page,
// and anything else must be a power of two no smaller than a page and no larger than user space.
// Throws InvalidParameterException otherwise.
inline size_t placementAlignment(size_t alignment) {
  if (!alignment) {
    return kPageSize;
  }

  if ((alignment & (alignment - 1)) || (alignment < kPageSize) || (alignment > kUserAddressLimit)) {
    throw InvalidParameterException();
  }

  return alignment;
}

// Used by the statistics and the self test. Read without the pool lock, since a total is only ever
// approximately current anyway.
size_t poolFreePages();
uint32_t poolFreeBlocks(unsigned order);

void dumpPoolMemory();

// Fills in the pool description for the system call. Kept here for the same reason as regionInfo.
void poolInfo(desktop::SystemPoolInfo &into);

// Held while a pageset's account changes, and while an account's list of pagesets does. Defined in
// account.cpp, which explains its place in the lock order.
extern Spinlock ChargeLock;
} // namespace desktop::kernel
