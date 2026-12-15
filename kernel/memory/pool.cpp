/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pool support
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <base/system/system.h>

#include <atomic>
#include <cstdio>

namespace desktop::kernel {

// Buddy allocator for 1 GB of kernel virtual address space at Layout.pool, which boot chooses
// (kernel/layout.md).
// Free blocks use bitmaps because unmapped addresses cannot store free-list links.
// Requests round up to a power of two; physical pages are committed separately.

// Pages the kernel holds, per KernelUse. Pool commits are counted by commitPages and released by
// decommitPages and freePool; other uses call countKernelPages. Relaxed, since nothing is ordered
// against a total.
static std::atomic<uint64_t> KernelPages[static_cast<size_t>(KernelUse::kCount)];

static std::atomic<uint64_t> &kernelPagesFor(KernelUse use) {
  return KernelPages[static_cast<size_t>(use)];
}

static constexpr size_t kNumPages = 0x40000;
static void *poolBase() { return reinterpret_cast<void *>(Layout.pool); }

// The largest block is the whole pool, so the pool starts as one block and a buddy index is a plain
// XOR, with no base to subtract (unlike physical memory, whose regions start wherever the firmware
// says).
static_assert((size_t{1} << kPoolMaxOrder) == kNumPages);

// Index of no block. Distinct from kNoBlock, the physical allocator's sentinel, which is a page
// index within a region.
static constexpr size_t kNoPoolBlock = ~size_t{0};

// Blocks at `order`, and bitmap words needed to track them. Both are constant expressions, so the
// arrays below are sized at compile time and each order's offset is free to compute.
static constexpr size_t slotsInOrder(unsigned order) { return kNumPages >> order; }
static constexpr size_t wordsInOrder(unsigned order) { return (slotsInOrder(order) + 63) / 64; }
static constexpr size_t summaryWordsInOrder(unsigned order) {
  return (wordsInOrder(order) + 63) / 64;
}

static constexpr size_t orderOffset(unsigned order) noexcept {
  size_t offset = 0;
  for (unsigned i = 0; i < order; ++i) {
    offset += wordsInOrder(i);
  }

  return offset;
}

static constexpr size_t summaryOffset(unsigned order) noexcept {
  size_t offset = 0;
  for (unsigned i = 0; i < order; ++i) {
    offset += summaryWordsInOrder(i);
  }

  return offset;
}

// Whether a block of exactly this order starts at each index, and whether it is free. Allocated
// blocks keep their start bit so their size is known when freed by address alone.
static uint64_t BlockStart[orderOffset(kPoolOrderCount)];
static uint64_t BlockFree[orderOffset(kPoolOrderCount)];

// One bit per word of BlockFree, so finding a free block does not require a linear scan. A summary
// word covers 64 bitmap words: 64 reads for all of order zero, and one for every order above five.
static uint64_t FreeSummary[summaryOffset(kPoolOrderCount)];

// Maintained rather than computed, as in the physical allocator: they are used by the statistics
// and the self test, and walking a bitmap under the pool lock to compute them would be wasteful.
static uint32_t FreeBlocks[kPoolOrderCount];
static size_t FreePages;

static bool PoolInitialized;
static Spinlock poolLock{"kernel pool"};

static bool testBit(const uint64_t *words, size_t index) {
  return words[index / 64] & (uint64_t{1} << (index % 64));
}

static void setBit(uint64_t *words, size_t index) {
  words[index / 64] |= uint64_t{1} << (index % 64);
}

static void clearBit(uint64_t *words, size_t index) {
  words[index / 64] &= ~(uint64_t{1} << (index % 64));
}

static bool isStart(unsigned order, size_t index) {
  return testBit(BlockStart + orderOffset(order), index >> order);
}

static bool isFree(unsigned order, size_t index) {
  return testBit(BlockFree + orderOffset(order), index >> order);
}

static void markStart(unsigned order, size_t index) {
  setBit(BlockStart + orderOffset(order), index >> order);
}

static void clearStart(unsigned order, size_t index) {
  clearBit(BlockStart + orderOffset(order), index >> order);
}

// A summary bit covers a whole bitmap word, so it is set with the word's first free block and
// cleared with its last.
static void addFree(unsigned order, size_t index) {
  auto slot = index >> order;
  setBit(BlockFree + orderOffset(order), slot);
  setBit(FreeSummary + summaryOffset(order), slot / 64);
  ++FreeBlocks[order];
}

static void removeFree(unsigned order, size_t index) {
  auto slot = index >> order;
  auto words = BlockFree + orderOffset(order);
  clearBit(words, slot);

  if (!words[slot / 64]) {
    clearBit(FreeSummary + summaryOffset(order), slot / 64);
  }

  --FreeBlocks[order];
}

// The lowest free block of exactly this order, or kNoPoolBlock.
static size_t findFree(unsigned order) {
  auto summary = FreeSummary + summaryOffset(order);
  auto words = BlockFree + orderOffset(order);

  for (size_t i = 0; i < summaryWordsInOrder(order); ++i) {
    if (!summary[i]) {
      continue;
    }

    auto word = i * 64 + lowestSetBit(summary[i]);
    return ((word * 64) + lowestSetBit(words[word])) << order;
  }

  return kNoPoolBlock;
}

// The order of the block starting at `index`, or kPoolOrderCount if none starts there.
//
// Only one order can claim an index, since a block's start bit is set only at its own order. The
// alignment check rules out orders the index is not aligned to; otherwise a block starting at a
// lower index could be mistaken for one starting here.
static unsigned orderAt(size_t index) {
  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    if (!(index & ((size_t{1} << order) - 1)) && isStart(order, index)) {
      return order;
    }
  }

  return kPoolOrderCount;
}

// The block containing an address, which need not start there. Exactly one block covers any pool
// page, and every candidate tried covers the index by construction, so the first order that matches
// is correct.
static unsigned orderCovering(size_t index, size_t &base) {
  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    base = index & ~((size_t{1} << order) - 1);
    if (isStart(order, base)) {
      return order;
    }
  }

  return kPoolOrderCount;
}

// The pool page index of an address, panicking for anything outside the pool (for example a direct
// map pointer, which would otherwise index far past the bitmap).
static size_t pageIndex(const void *address) {
  if ((address < poolBase()) || (address >= addPtr(poolBase(), kNumPages * kPageSize))) {
    panic("An address outside the pool was given back to it");
  }

  return (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase())) /
         kPageSize;
}

// The locked part of reserving. Returns kNoPoolBlock rather than throwing, so the caller can report
// the shortage itself.
static size_t takeBlock(unsigned order) {
  Spinlock::Region lock(poolLock);

  for (auto available = order; available < kPoolOrderCount; ++available) {
    auto index = findFree(available);
    if (index == kNoPoolBlock) {
      continue;
    }

    removeFree(available, index);
    clearStart(available, index);

    // Split down, keeping the lower half each time and freeing the upper half, so the returned
    // address is the block's start.
    while (available > order) {
      --available;
      auto buddy = index + (size_t{1} << available);
      markStart(available, buddy);
      addFree(available, buddy);
    }

    markStart(order, index);
    FreePages -= size_t{1} << order;
    return index;
  }

  return kNoPoolBlock;
}

// The order of the block at `index`, panicking on anything that is not an allocated block start.
//
// The block stays allocated so the caller can unmap its pages outside the lock without anything
// else reaching them. The state is checked here rather than by the caller, since a check outside
// the lock could let two processors free the same reservation.
static unsigned claimBlock(size_t index) {
  Spinlock::Region lock(poolLock);

  auto order = orderAt(index);
  if (order == kPoolOrderCount) {
    panic("A pool reservation was freed at an address inside it rather than at its start");
  }

  if (isFree(order, index)) {
    panic("A pool reservation was freed twice");
  }

  return order;
}

static void releaseBlock(size_t index, unsigned order) {
  Spinlock::Region lock(poolLock);

  FreePages += size_t{1} << order;
  clearStart(order, index);

  // Merge upward while the buddy is free and unsplit. A split buddy still has a start bit at a
  // lower order, which is why both conditions are checked.
  while (order < kPoolMaxOrder) {
    auto buddy = index ^ (size_t{1} << order);
    if (!isStart(order, buddy) || !isFree(order, buddy)) {
      break;
    }

    removeFree(order, buddy);
    clearStart(order, buddy);

    index = std::min(index, buddy);
    ++order;
  }

  markStart(order, index);
  addFree(order, index);
}

// Panics on any commit or decommit of something the pool did not hand out, before touching a page
// table entry. Under the lock because another processor may be splitting or merging the block.
static void checkCommittable(size_t index, size_t pages) {
  Spinlock::Region lock(poolLock);

  size_t base;
  auto order = orderCovering(index, base);

  if (order == kPoolOrderCount) {
    panic("Pages outside any pool reservation were committed or decommitted");
  }

  if (isFree(order, base)) {
    panic("Pages of a pool reservation that was already free were committed or decommitted");
  }

  if (index + pages > base + (size_t{1} << order)) {
    panic("A commit ran past the end of the pool reservation it began in");
  }
}

// Pages unmapped between invalidations.
//
// Freed pages must be held until after the invalidation, since a page freed while a stale TLB entry
// still names it could be reallocated and zeroed under a processor still using it. A fixed array
// rather than a vector because the kernel heap returns slabs through here, and growing a vector
// would allocate from inside the heap.
//
// A run that frees nothing never fills the batch, so it costs one invalidation regardless of
// length.
static constexpr size_t kUnmapBatch = 64;

size_t unmapPageRange(void *address, size_t pages, bool freePages) {
  physaddr_t pending[kUnmapBatch];
  size_t held = 0;
  size_t start = 0;
  size_t detached = 0;

  for (size_t i = 0; i < pages; ++i) {
    auto physical = detachPage(addPtr(address, i * kPageSize));
    if (physical) {
      ++detached;
    }

    if (physical && freePages) {
      pending[held++] = physical;
    }

    if ((held < kUnmapBatch) && (i + 1 < pages)) {
      continue;
    }

    invalidateTlbRange(addPtr(address, start * kPageSize), i + 1 - start);

    for (size_t j = 0; j < held; ++j) {
      freePage(pending[j]);
    }

    held = 0;
    start = i + 1;
  }

  return detached;
}

// What happens to a reservation's pages when it is freed.
enum class Decommit {
  // Nothing: the caller already unmapped them, via decommitPages.
  kNone,

  // Returned to the physical allocator, since the pool allocated them.
  kFree,

  // Only unmapped, since they belong to whoever asked for them to be mapped.
  kUnmap,
};

// Returns the pages unmapped, which for kFree are pages commitPages counted and the caller must
// subtract. Unmapped I/O space is device registers the kernel never owned, and was never counted.
static size_t releaseReservation(void *address, Decommit decommit) {
  auto index = pageIndex(address);
  auto order = claimBlock(index);
  auto pages = size_t{1} << order;

  size_t taken = 0;
  if (decommit != Decommit::kNone) {
    taken = unmapPageRange(address, pages, decommit == Decommit::kFree);
  }

  // Every page of the block, including those past the request that were never committed. Those are
  // reserved but not mapped, which is what freePte expects.
  for (size_t i = 0; i < pages; ++i) {
    freePte(addPtr(address, i * kPageSize));
  }

  releaseBlock(index, order);
  return taken;
}

size_t poolFreePages() { return FreePages; }

uint32_t poolFreeBlocks(unsigned order) { return FreeBlocks[order]; }

void initializePool() {
  FreePages = kNumPages;
  markStart(kPoolMaxOrder, 0);
  addFree(kPoolMaxOrder, 0);
  PoolInitialized = true;
}

// reserveMapping, returning null rather than throwing.
static void *tryReserveMapping(size_t size) {
  // initializePool must have run: the free lists need initialization, and allocating before it
  // would hand out an address the allocator does not know it owns.
  assert(PoolInitialized);

  // At least one page, so a zero-byte request still produces a block that can be freed.
  auto pages = std::max<size_t>(alignUp(size, kPageSize) / kPageSize, 1);
  auto order = ceilLog2(pages);

  auto index = (order > kPoolMaxOrder) ? kNoPoolBlock : takeBlock(order);
  if (index == kNoPoolBlock) {
    DbgPrintf("Out of address space (%zu pages requested)", pages);
    return nullptr;
  }

  auto address = addPtr(poolBase(), index * kPageSize);

  // Reserve entries for every page of the block, not just those requested. The block is what gets
  // freed, and freeReservation is only given an address; it works out the rest from the recorded
  // order.
  for (size_t i = 0; i < (size_t{1} << order); ++i) {
    if (!reservePte(addPtr(address, i * kPageSize))) {
      while (i--) {
        freePte(addPtr(address, i * kPageSize));
      }

      releaseBlock(index, order);
      return nullptr;
    }
  }

  return address;
}

// commitPages, returning false rather than throwing.
static bool tryCommitPages(void *start, size_t size, MemoryPermissions permissions, KernelUse use) {
  auto pages = pagesInSpan(start, size);
  checkCommittable(pageIndex(start), pages);
  start = pageAlign(start);

  for (size_t i = 0; i < pages; ++i) {
    auto page = tryAllocatePages(0, false);
    if (!page) {
      unmapPageRange(start, i, true);
      return false;
    }
    mapPage(addPtr(start, i * kPageSize), page, permissions);
  }

  // Counted here because this is how the kernel's own address space gets memory: the heap and
  // kernel stacks both come through here.
  //
  // The matching subtractions are wherever those pages are released, which includes freePool's path
  // through releaseReservation as well as decommitPages.
  kernelPagesFor(use).fetch_add(pages, std::memory_order_relaxed);
  return true;
}

void *tryAllocatePool(size_t size, MemoryPermissions permissions, KernelUse use) {
  assert((permissions == MemoryPermissions::kRead) ||
         (permissions == MemoryPermissions::kReadWrite));

  auto start = tryReserveMapping(size);
  if (start && !tryCommitPages(start, size, permissions, use)) {
    freeReservation(start);
    return nullptr;
  }

  return start;
}

// Throws for the functions below, with the reserve for the exception as in allocatePages.
[[noreturn]] static void outOfMemory(size_t size) {
  DbgPrintf("Out of memory for the kernel (%zu KB requested)", size / 1024);
  MemoryReserve::Region reserve;
  throw OutOfMemoryException();
}

void *reserveMapping(size_t size) {
  auto start = tryReserveMapping(size);
  if (!start) {
    outOfMemory(size);
  }
  return start;
}

void *allocatePool(size_t size, MemoryPermissions permissions, KernelUse use) {
  auto start = tryAllocatePool(size, permissions, use);
  if (!start) {
    outOfMemory(size);
  }
  return start;
}

void commitPages(void *start, size_t size, MemoryPermissions permissions, KernelUse use) {
  if (!tryCommitPages(start, size, permissions, use)) {
    outOfMemory(size);
  }
}

// Rounds the same way commitPages does, so an unaligned start does not leave a committed page
// behind.
void decommitPages(void *address, size_t size, KernelUse use) {
  auto pages = pagesInSpan(address, size);
  checkCommittable(pageIndex(address), pages);
  kernelPagesFor(use).fetch_sub(unmapPageRange(pageAlign(address), pages, true),
                                std::memory_order_relaxed);
}

uint64_t kernelPageCount(KernelUse use) {
  return kernelPagesFor(use).load(std::memory_order_relaxed);
}

uint64_t kernelPageCount() {
  uint64_t total = 0;
  for (const auto &pages : KernelPages) {
    total += pages.load(std::memory_order_relaxed);
  }

  return total;
}

void countKernelPages(KernelUse use, int64_t pages) {
  kernelPagesFor(use).fetch_add(static_cast<uint64_t>(pages), std::memory_order_relaxed);
}

void freeReservation(void *address) { releaseReservation(address, Decommit::kNone); }

void freePool(void *address, KernelUse use) {
  kernelPagesFor(use).fetch_sub(releaseReservation(address, Decommit::kFree),
                                std::memory_order_relaxed);
}

void *mapIoSpace(physaddr_t physical, size_t size, MemoryPermissions permissions,
                 MemoryCache cache) {
  auto pages = pagesInSpan(physical, size);
  auto offset = pageOffset(physical);
  physical = pageAlign(physical);

  void *address = reserveMapping(pages * kPageSize);
  for (size_t i = 0; i < pages; ++i) {
    mapPage(addPtr(address, i * kPageSize), physical + i * kPageSize, permissions, cache);
  }

  return addPtr(address, offset);
}

void unmapIoSpace(void *address) {
  // The pointer mapIoSpace returned includes the physical address's offset within its page; the
  // reservation starts at the page boundary.
  releaseReservation(pageAlign(address), Decommit::kUnmap);
}

static_assert(kPoolOrderCount == desktop::kPoolOrderCount);

// Under the pool lock, as regionInfo is under the allocator's, so the free count and the free
// blocks come from one moment.
void poolInfo(desktop::SystemPoolInfo &into) {
  into = {};
  into.pages = kNumPages;
  into.magazinePages = magazinePageCount();

  Spinlock::Region lock(poolLock);
  into.freePages = FreePages;
  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    into.freeBlocks[order] = FreeBlocks[order];
  }
}

void dumpPoolMemory() {
  // Uses the same data as the system call, as dumpPhysicalMemory does.
  desktop::SystemPoolInfo described;
  poolInfo(described);

  DbgPrintf("Kernel pool: %zu MB free of %zu MB at %p", described.freePages * kPageSize / 0x100000,
            described.pages * kPageSize / 0x100000, poolBase());

#ifdef DBG
  // Built into one line, since DbgPrintf prefixes every call with a file and line and nineteen of
  // those would bury the numbers.
  char blocks[256];
  size_t offset = 0;
  for (unsigned order = 0; (order < kPoolOrderCount) && (offset < sizeof(blocks)); ++order) {
    if (!described.freeBlocks[order]) {
      continue;
    }

    auto written = snprintf(blocks + offset, sizeof(blocks) - offset, " %u:%u", order,
                            described.freeBlocks[order]);
    offset = std::min(offset + written, sizeof(blocks) - 1);
  }

  DbgPrintf("  Free blocks%s", offset ? blocks : " none");
#endif
}
} // namespace desktop::kernel
