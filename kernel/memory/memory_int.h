/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

namespace desktop {
struct SystemRegionInfo;
struct SystemPoolInfo;
} // namespace desktop

namespace desktop::kernel {

// The buddy allocator's largest block, four megabytes. Orders run from zero to this inclusive, so
// there are one more free lists than the number here.
constexpr unsigned kMaxOrder = kMaxAllocationOrder;
constexpr unsigned kOrderCount = kMaxOrder + 1;

constexpr uint32_t pagesInOrder(unsigned order) { return uint32_t{1} << order; }
constexpr uint64_t bytesInOrder(unsigned order) { return uint64_t{kPageSize} << order; }

// What a page is, in two bytes.
//
// `order` means something only on the first page of a block, free or allocated. That is what lets
// freePage take an address and nothing else: the size of what is coming back is written where the
// address points, and the caller never has to remember it.
//
// The state is what makes the buddy test exact. Merging asks whether the block at the buddy's
// address is free and of the same order, and both halves of that question are two bytes at a
// known index.
enum class PageState : uint8_t {
  // Memory the kernel has withheld for good: the kernel image, the page database's own pages, the
  // boot archive, a firmware reservation. Freeing one is a bug, and panics.
  kReserved,

  // Usable memory that boot has not published yet. Exists only between initializePageDatabase and
  // publishFreePages, which is what makes markPageRangeInUse's precondition an exact test.
  kAvailable,

  // The first page of a free block of 2^order pages. Its first eight bytes are a FreeBlockLink.
  kFree,

  // The first page of an allocated block of 2^order pages.
  kInUse,

  // A single page parked in a processor's magazine, which is to say allocated to the allocator
  // itself. Distinct from kInUse so that a page freed twice is still caught the second time
  // rather than cached twice and handed to two callers.
  kMagazine,

  // A page inside a block that is not its first. Never a merge candidate, which is why the tail
  // of every block is written on both split and merge rather than left as it was.
  kTail,
};

struct PageInfo {
  uint8_t order;
  PageState state;
};

static_assert(sizeof(PageInfo) == 2);

// The index of no block. A region cannot be more than 2^32 pages, because the direct map stops at
// 512 GB, so an index fits in thirty-two bits with the sentinel to spare.
constexpr uint32_t kNoBlock = 0xffffffff;

// The free list, held in the first eight bytes of each free block's own first page and reached
// through the direct map. Free memory is the one place with nothing to preserve, and keeping the
// links there is what holds PageInfo to two bytes -- eight bytes a page of side table would cost
// four times what the pages themselves describe.
//
// Doubly linked, because merging has to pull a buddy out of the middle of a list.
//
// The indices are relative to the region's first page rather than absolute page frame numbers, so
// that they fit in thirty-two bits wherever in memory the region happens to be.
struct FreeBlockLink {
  uint32_t next;
  uint32_t previous;
};

static_assert(sizeof(FreeBlockLink) <= kPageSize);

// One contiguous run of usable physical memory and everything the allocator knows about it.
//
// There is one per range the firmware described, cut where a cut makes an answer cheap: at four
// gigabytes, so that a bounded request is a choice of region; and at the top of the direct map,
// because a page nothing can reach is a page nothing can zero. Neither cut costs any coalescing,
// because both boundaries are aligned far beyond the largest block the allocator can form.
//
// Regions never overlap, so a block never spans two of them and a buddy search stops at a
// region's own edges.
struct MemoryRegion {
  physaddr_t base;
  uint64_t basePfn;
  uint32_t pages;

  // The two bytes per page, in the direct map. Carved out of a region -- not always this one; a
  // region too small to describe itself borrows the room from the largest.
  PageInfo *info;
  physaddr_t metadataBase;
  uint32_t metadataPages;

  // The first block on each order's list, and how many are on it. The count is kept rather than
  // walked: it is what the statistics print and what the self test compares, and walking a list
  // under the allocator lock to answer either would be absurd.
  uint32_t freeList[kOrderCount];
  uint32_t freeBlocks[kOrderCount];

  uint32_t freePages;
  uint32_t reservedPages;
};

// Every range a machine may describe, doubled because the four gigabyte cut can turn each of them
// into two.
constexpr size_t kMaxRegions = 2 * boot::kMaxMemoryRanges;

extern MemoryRegion Regions[kMaxRegions];
extern size_t RegionCount;

// The region an address is in, or null for an address in a hole or past the end of memory. Both
// are lock free: the region table is written once, during initializePageDatabase, and is read only
// from then on.
MemoryRegion *findRegion(physaddr_t address);
PageInfo *getPageInfo(physaddr_t address);

// Hands everything boot did not claim to the allocator, and reports what there is. Called once,
// from initializeMemory, before anything can allocate.
void publishFreePages();
void dumpPhysicalMemory();

// The regions, as the system call reports them, and how many were written.
//
// The one place the region state is read out, so that the debug print above and the system call
// cannot become two accounts of it. Fills the shape the call reports rather than one of its own,
// for the reason Process::list does: a second struct with the same fields would be a second place
// to add the next one.
size_t regionInfo(desktop::SystemRegionInfo *into, size_t count);

// Pages parked in the processors' magazines: taken from the allocator and not handed out, so the
// free count understates by them.
uint64_t magazinePageCount();

#ifdef DBG
void physicalSelfTest();
void poolSelfTest();
void pagesetSelfTest();
void pagerSelfTest();
void compressSelfTest();

// Unlike the others, this one runs on a thread rather than on the boot stack: a reserve region
// belongs to the thread that opened it, and there is none to charge one to until the scheduler has
// started. reclaimThread runs it before its first sweep.
void memoryReserveSelfTest();
#endif

// The pool's largest block is the whole of it, so its orders run further than the physical
// allocator's -- there is no ceiling on a reservation short of the region itself.
constexpr unsigned kPoolMaxOrder = 18;
constexpr unsigned kPoolOrderCount = kPoolMaxOrder + 1;

// What the statistics print and what the self test compares. Read without the pool lock, which is
// what both callers want: a number that was true a moment ago is what a total is either way.
size_t poolFreePages();
uint32_t poolFreeBlocks(unsigned order);

void dumpPoolMemory();

// The pool, as the system call reports it. Read out here for the reason regionInfo is.
void poolInfo(desktop::SystemPoolInfo &into);
void freePool(void *address);
} // namespace desktop::kernel
