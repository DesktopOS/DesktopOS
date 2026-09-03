/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pool support
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <base/system/system.h>

#include <atomic>
#include <cstdio>

namespace desktop::kernel {

// The kernel's own address space, handed out by a buddy allocator over one gigabyte at kPoolBase.
//
// It is the same allocator as the one over physical memory next door, with one thing changed. That
// one keeps its free lists inside the free pages themselves, which is what holds its per-page
// metadata to two bytes. Free address space has no such room: there is nothing mapped there to
// write a link into. So the lists become bitmaps -- one bit per block per order -- which together
// cost two bits a page rather than the ten bytes a page that links indexed by page would.
//
// The exchange is a good one twice over. A buddy test is now a bit read rather than a state and an
// order compared, and nothing has to be stamped over the pages inside a block, because being inside
// a block is the absence of a bit rather than a value that could be left over from a previous life.
//
// What it costs is rounding: a request becomes a block of 2^order pages. That is paid in address
// space and nowhere else, because committing is a separate step -- the pages of a block past the
// ones asked for are reserved rather than mapped. The pool occupies one gigabyte of a slot that is
// five hundred and twelve of them.

// How many pages the kernel has behind its own address space, maintained by the two calls at the
// bottom of this file. Relaxed, because nothing orders anything against a total.
static std::atomic<uint64_t> KernelPages;

static constexpr size_t kNumPages = 0x40000;
static void *const kPoolBase = reinterpret_cast<void *>(0xfffffe8000000000);

// The largest block is the whole pool, so the region starts life as one block and the buddy of an
// index is a plain exclusive-or on it -- there is no base to subtract out first, as there is over
// physical memory, where a region begins wherever the firmware said.
static_assert((size_t{1} << kPoolMaxOrder) == kNumPages);

// The index of no block. Not kNoBlock, which is the physical allocator's sentinel and a page count
// into a region rather than a page count into the pool.
static constexpr size_t kNoPoolBlock = ~size_t{0};

// Order `order` divides the pool into this many blocks, and needs this many words to say which of
// them are there. Both are constant expressions, so the arrays below are sized at compile time and
// an order's place in them costs nothing to find at run time.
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

// Whether a block of exactly this order begins here, and whether it is free. Two questions rather
// than one because an allocated block still has to say how big it is: that is what lets a caller
// give a reservation back by naming its address alone.
static uint64_t BlockStart[orderOffset(kPoolOrderCount)];
static uint64_t BlockFree[orderOffset(kPoolOrderCount)];

// One bit per word of BlockFree, so that finding a free block is not the scan this allocator
// replaced. A summary word covers sixty-four bitmap words, which answers order zero's whole
// gigabyte in sixty-four reads and every order above five in one.
static uint64_t FreeSummary[summaryOffset(kPoolOrderCount)];

// Kept rather than walked, for the same reason the physical allocator keeps them: they are what the
// statistics print and what the self test compares, and walking a bitmap under the pool lock to
// answer either would be absurd.
static uint32_t FreeBlocks[kPoolOrderCount];
static size_t FreePages;

static bool PoolInitialized;
static Spinlock poolLock;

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

// The summary bit stands for a whole word of the bitmap, so it goes up with the first block in that
// word and only comes down with the last.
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

// The order of the block beginning at `index`, or kPoolOrderCount if no block begins there.
//
// Only one order can claim an index, because a block is entered in BlockStart at the order it is
// and nowhere else. An index that is not aligned to an order cannot be a block of that order at
// all, which is what the alignment test is for: without it, the bits of a block that does begin at
// a lower index would answer for one that does not begin here.
static unsigned orderAt(size_t index) {
  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    if (!(index & ((size_t{1} << order) - 1)) && isStart(order, index)) {
      return order;
    }
  }

  return kPoolOrderCount;
}

// The block an address falls inside, which is not necessarily one that begins there. Exactly one
// block covers any pool page, and every candidate this tries covers the index by construction, so
// the first order that answers is the right one -- a smaller block reaching the same index would
// have to begin at a page the covering block has no start bit on.
static unsigned orderCovering(size_t index, size_t &base) {
  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    base = index & ~((size_t{1} << order) - 1);
    if (isStart(order, base)) {
      return order;
    }
  }

  return kPoolOrderCount;
}

// The pool page an address is on, with everything that is not a pool address turned into a panic.
//
// The assert this replaces had a lower bound and no upper one, so an address above the pool -- a
// direct map pointer, say -- indexed the bitmap far past its end and wrote whatever was there.
static size_t pageIndex(const void *address) {
  if ((address < kPoolBase) || (address >= addPtr(kPoolBase, kNumPages * kPageSize))) {
    panic("An address outside the pool was given back to it");
  }

  return (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(kPoolBase)) /
         kPageSize;
}

// The whole of the locked work behind a reservation. Returns kNoPoolBlock rather than throwing, so
// that the caller reports the shortage in its own terms.
static size_t takeBlock(unsigned order) {
  Spinlock::Region lock(poolLock);

  for (auto available = order; available < kPoolOrderCount; ++available) {
    auto index = findFree(available);
    if (index == kNoPoolBlock) {
      continue;
    }

    removeFree(available, index);
    clearStart(available, index);

    // Split down, keeping the lower half each time and putting the upper half back. Keeping the
    // lower half is what makes the address that comes out the address the block started at.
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

// The order of the block at `index`, with every way of naming it wrongly turned into a panic first.
//
// The block stays allocated, so the caller can take its pages down outside the lock and nothing
// else can reach them while it does. The state is checked here and not by the caller, because a
// check outside the lock is two processors freeing the same reservation and both finding it in use.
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

  // Merge upwards for as long as the other half of the block this one was split out of is itself
  // free and unsplit. A buddy that has been split is still a start bit at a lower order, which is
  // why both questions are asked and not just whether it is free.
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

// Every way a commit or a decommit can name something the pool did not hand out, turned into a
// panic before a page table entry is touched. Under the lock because the block it reads is one
// another processor may be splitting or merging.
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

// How many pages come down between shootdowns.
//
// The addresses of the pages being given back have to outlive the invalidation -- a page returned
// while an entry still names it can be handed to another processor and zeroed underneath whoever is
// still translating through the stale entry it left behind -- and this is where they wait. A fixed
// array rather than a vector because the kernel heap gives slabs back through here, and a vector
// growing would ask the heap for room from inside it.
//
// A run that gives nothing back never fills it, and so costs one invalidation however long it is.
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

// What becomes of the pages behind a reservation when it goes back.
enum class Decommit {
  // Nothing. The caller has already taken them down, which is what decommitPages is for.
  kNone,

  // They go back to the physical allocator, because the pool is where they came from.
  kFree,

  // They are only unmapped, because they belong to whoever asked for them to be mapped.
  kUnmap,
};

static void releaseReservation(void *address, Decommit decommit) {
  auto index = pageIndex(address);
  auto order = claimBlock(index);
  auto pages = size_t{1} << order;

  if (decommit != Decommit::kNone) {
    auto taken = unmapPageRange(address, pages, decommit == Decommit::kFree);

    // Only the pages commitPages counted. A reservation being unmapped rather than freed is io
    // space, whose pages are a device's registers and were never the kernel's to hold.
    if (decommit == Decommit::kFree) {
      KernelPages.fetch_sub(taken, std::memory_order_relaxed);
    }
  }

  // Every page of the block, including the ones past the request that were never committed. Those
  // are reserved rather than mapped, which is exactly what freePte expects.
  for (size_t i = 0; i < pages; ++i) {
    freePte(addPtr(address, i * kPageSize));
  }

  releaseBlock(index, order);
}

size_t poolFreePages() { return FreePages; }

uint32_t poolFreeBlocks(unsigned order) { return FreeBlocks[order]; }

void initializePool() {
  FreePages = kNumPages;
  markStart(kPoolMaxOrder, 0);
  addFree(kPoolMaxOrder, 0);
  PoolInitialized = true;
}

void *reserveMapping(size_t size) {
  // The bitmap this replaced needed no initialization, being zeroed .bss, so nothing had to run
  // before the first reservation. A free list does, and this is what says so rather than handing
  // out an address the allocator does not believe it owns.
  assert(PoolInitialized);

  // At least one page, so that a request for nothing still produces a block that can be given back.
  auto pages = std::max<size_t>(alignUp(size, kPageSize) / kPageSize, 1);
  auto order = ceilLog2(pages);

  auto index = (order > kPoolMaxOrder) ? kNoPoolBlock : takeBlock(order);
  if (index == kNoPoolBlock) {
    DbgPrintf("Out of address space (%zu pages requested)", pages);
    throw OutOfMemoryException();
  }

  auto address = addPtr(kPoolBase, index * kPageSize);

  // Every page of the block and not only the pages asked for. The block is the unit that comes
  // back, so its entries have to be there across the whole of it: freeReservation is told an
  // address and nothing else, and works the rest out from the order that was recorded here.
  size_t highest = 0;
  try {
    for (; highest < (size_t{1} << order); ++highest) {
      reservePte(addPtr(address, highest * kPageSize));
    }
  } catch (OutOfMemoryException &e) {
    for (size_t i = 0; i < highest; ++i) {
      freePte(addPtr(address, i * kPageSize));
    }

    releaseBlock(index, order);
    DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
    throw;
  }

  return address;
}

void *allocatePool(size_t size, MemoryPermissions permissions) {
  assert((permissions == MemoryPermissions::kRead) ||
         (permissions == MemoryPermissions::kReadWrite));

  void *start = reserveMapping(size);

  try {
    commitPages(start, size, permissions);
  } catch (OutOfMemoryException &e) {
    freeReservation(start);
    throw;
  }

  return start;
}

void commitPages(void *start, size_t size, MemoryPermissions permissions) {
  auto pages = pagesInSpan(start, size);
  checkCommittable(pageIndex(start), pages);
  start = pageAlign(start);

  size_t highest = 0;
  try {
    for (; highest < pages; ++highest) {
      mapPage(addPtr(start, highest * kPageSize), allocatePage(false), permissions);
    }
  } catch (OutOfMemoryException &e) {
    unmapPageRange(start, highest, true);
    DbgPrintf("Out of physical memory (%zu pages requested)", pages);
    throw;
  }

  // Counted here because this is the one place the kernel takes a page of memory for itself.
  // Everything the kernel grows reaches it: the slab allocator, a thread's kernel stack, a
  // pageset's slot table, the vector behind a range allocator. Counting the callers instead would
  // be a list to keep up to date, and one that fell behind silently.
  //
  // The matching subtractions are wherever those pages go back, which is not only decommitPages:
  // freePool takes a whole block down through releaseReservation without passing through it.
  KernelPages.fetch_add(pages, std::memory_order_relaxed);
}

// Rounded the same way commitPages rounds. The two disagreed -- one counted the pages a span
// touches and the other the pages a size covers -- so an unaligned start committed a page that the
// matching decommit then left behind.
void decommitPages(void *address, size_t size) {
  auto pages = pagesInSpan(address, size);
  checkCommittable(pageIndex(address), pages);
  KernelPages.fetch_sub(unmapPageRange(pageAlign(address), pages, true), std::memory_order_relaxed);
}

uint64_t kernelPageCount() { return KernelPages.load(std::memory_order_relaxed); }

void freeReservation(void *address) { releaseReservation(address, Decommit::kNone); }

void freePool(void *address) { releaseReservation(address, Decommit::kFree); }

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
  // The pointer mapIoSpace returned carries whatever offset the physical address had within its
  // page, and the reservation began at the start of that page.
  releaseReservation(pageAlign(address), Decommit::kUnmap);
}

static_assert(kPoolOrderCount == desktop::kPoolOrderCount);

void poolInfo(desktop::SystemPoolInfo &into) {
  into = {};
  into.base = reinterpret_cast<uint64_t>(kPoolBase);
  into.pages = kNumPages;
  into.freePages = FreePages;
  into.magazinePages = magazinePageCount();

  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    into.freeBlocks[order] = FreeBlocks[order];
  }
}

void dumpPoolMemory() {
  // Out of the same reader the system call answers from, for the reason dumpPhysicalMemory is.
  desktop::SystemPoolInfo described;
  poolInfo(described);

  DbgPrintf("Kernel pool: %zu MB free of %zu MB at %p", described.freePages * kPageSize / 0x100000,
            described.pages * kPageSize / 0x100000, kPoolBase);

#ifdef DBG
  // One line rather than one an order, because DbgPrintf puts a file and a line number in front of
  // every call and nineteen of those would bury the numbers.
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
