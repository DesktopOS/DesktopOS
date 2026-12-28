/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compressed page store
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <desktop/lz4.h>
#include <kernel/compress.h>

// A store of variable-length blocks, built from whole pages and accessed through the direct map.
//
// Structured like the physical allocator one level down: each page describes its own contents, so a
// block's address alone identifies its size class, with no side table to keep in sync. See
// kernel/memory/compression.md.
namespace desktop::kernel {
namespace {

// Block size granularity. Fine enough that a page compressing to just over a boundary wastes
// little, coarse enough that the class number fits beside the block index in a handle.
constexpr size_t kGranularity = 64;

// The header at the front of every store page, which makes blocks self-identifying. Sized to the
// granularity so the blocks after it stay aligned.
constexpr size_t kHeaderSize = 64;

constexpr size_t kUsableBytes = kPageSize - kHeaderSize;

// The largest class, the one value here that is derived rather than chosen.
//
// A store page holds floor(kUsableBytes / size) blocks, so a class's compression ratio is exactly
// its blocks per page. A class holding one block per page saves nothing and costs a decompression
// on every touch, so the largest useful class is the largest that fits twice: 1984 bytes at this
// granularity. Every store page therefore holds at least two pages' worth.
//
// Pages that do not compress to this size are left uncompressed.
constexpr size_t kMaxClass = (kUsableBytes / 2) / kGranularity;
constexpr size_t kMaxBlock = kMaxClass * kGranularity;
static_assert(kMaxBlock == 1984);

// Each block starts with its compressed length, since the decompressor cannot use the rounded-up
// block size, then when it was stored (see stampNow).
constexpr size_t kLengthPrefix = 4;
constexpr size_t kMaxCompressed = kMaxBlock - kLengthPrefix;

// Maximum blocks in a page (the smallest class's count), which sizes the bitmap.
constexpr size_t kMaxBlocks = kUsableBytes / kGranularity;
static_assert(kMaxBlocks <= 64);

// Handle field widths. A page of zeroes has no block, so its handle carries the time it was stored
// in the bits a block's handle uses for its place.
constexpr unsigned kIndexBits = 6;
constexpr CompressedHandle kIndexMask = (CompressedHandle{1} << kIndexBits) - 1;
constexpr unsigned kZeroBit = 35;
constexpr CompressedHandle kZeroHandle = CompressedHandle{1} << kZeroBit;
static_assert(kMaxBlocks <= (kIndexMask + 1));
static_assert(kCompressedAddressLimit == physaddr_t{kPageSize} << (kZeroBit - kIndexBits));

bool isZero(CompressedHandle handle) { return (handle & kZeroHandle) != 0; }

// How soon after it was stored a page must come back to count as a quick decompression, in seconds.
constexpr uint16_t kQuickSeconds = 10;

struct StorePage {
  uint8_t sizeClass;
  uint8_t blocks;
  uint8_t used;
  uint64_t free;

  // The class's list of pages with free space, linked through the pages themselves so the store
  // allocates nothing for it. Doubly linked, like the physical allocator's free lists, since a page
  // that fills up must be removed from the middle.
  physaddr_t next;
  physaddr_t previous;
};

static_assert(sizeof(StorePage) <= kHeaderSize);

Spinlock StoreLock{"compressed store"};

// One list head per class; class zero is unused.
physaddr_t Partial[kMaxClass + 1];

// The compressor's working memory: 8 KB of match table and 2 KB of output.
//
// Not on the stack, which is four pages with a guard page below: 10 KB in one frame would leave
// too little room for a fault's frames. Not allocated, because the store is reached from the fault
// path and under a spinlock.
//
// This serializes compression across the machine, which the single sweep thread already does. The
// cost is that a fault freeing a block on another processor may spin for one compression
// (microseconds). A second compressing thread would need per-processor buffers.
struct Scratch {
  Lz4Table table;
  uint8_t block[kMaxCompressed];
};

Scratch Working;

std::atomic<uint64_t> CompressedPages;
std::atomic<uint64_t> StorePages;

// Pages stored since boot, the zero ones included.
std::atomic<uint64_t> Compressions;

// Pages decompressed since boot.
//
// Kept for the same reason as faultReclaims: a fault that decompresses and continues looks like one
// that never lacked memory.
std::atomic<uint64_t> Decompressions;

// Pages decompressed within kQuickSeconds of being stored, which shows whether the sweep chooses
// pages that are in use. See kernel/memory/compression.md#observability-and-limits.
std::atomic<uint64_t> QuickDecompressions;

// Pages offered that did not compress to the largest class.
std::atomic<uint64_t> Incompressible;

// Whether the monotonic clock runs. The store's self-test runs before the clock is calibrated, when
// it reads zero.
std::atomic_bool ClockRunning;

// Seconds since boot, as the 16 bits a block keeps, or zero before the clock runs. Wraps every 18
// hours, so a page restored a multiple of that after it was stored can count as quick.
uint16_t stampNow() {
  if (!ClockRunning.load(std::memory_order_relaxed)) {
    return 0;
  }

  return static_cast<uint16_t>(getMonotonicTicks() / 1000000);
}

// Counts a decompression, and a quick one if the page was stored with the clock running.
void countDecompression(uint16_t stamp) {
  Decompressions.fetch_add(1, std::memory_order_relaxed);
  if (!ClockRunning.load(std::memory_order_relaxed)) {
    return;
  }

  if (static_cast<uint16_t>(stampNow() - stamp) < kQuickSeconds) {
    QuickDecompressions.fetch_add(1, std::memory_order_relaxed);
  }
}

StorePage *headerOf(physaddr_t page) {
  return static_cast<StorePage *>(physicalAddressToVirtual(page));
}

size_t blockSizeOf(size_t sizeClass) { return sizeClass * kGranularity; }

uint8_t *blockAt(physaddr_t page, size_t sizeClass, size_t index) {
  return static_cast<uint8_t *>(physicalAddressToVirtual(page)) + kHeaderSize +
         index * blockSizeOf(sizeClass);
}

CompressedHandle handleFor(physaddr_t page, size_t index) {
  return ((page / kPageSize) << kIndexBits) | index;
}

physaddr_t pageOf(CompressedHandle handle) { return (handle >> kIndexBits) * kPageSize; }

size_t indexOf(CompressedHandle handle) { return handle & kIndexMask; }

// Removes a page from its class's list. Called with StoreLock held.
void unlink(physaddr_t page, StorePage &header) {
  if (header.previous) {
    headerOf(header.previous)->next = header.next;
  } else if (Partial[header.sizeClass] == page) {
    Partial[header.sizeClass] = header.next;
  }

  if (header.next) {
    headerOf(header.next)->previous = header.previous;
  }

  header.next = 0;
  header.previous = 0;
}

// Adds a page to the front of its class's list, where the next store looks. Called with StoreLock
// held.
void link(physaddr_t page, StorePage &header) {
  header.previous = 0;
  header.next = Partial[header.sizeClass];
  if (header.next) {
    headerOf(header.next)->previous = page;
  }

  Partial[header.sizeClass] = page;
}

// A new page for the class from the allocator, or zero if none is available. Called with StoreLock
// held.
physaddr_t growClass(size_t sizeClass) {
  physaddr_t page = 0;

  try {
    // Not zeroed: every byte read is written by a store first, and blocks are allocated from a
    // bitmap.
    page = allocatePage(false);
  } catch (const OutOfMemoryException &) {
    // The one place a shortage is handled rather than reported: compressPage's caller is partway
    // through unmapping an address space's entries, holds a page it must not lose, and can only act
    // on "not stored".
    return 0;
  }

  auto blocks = kUsableBytes / blockSizeOf(sizeClass);
  auto *header = headerOf(page);
  header->sizeClass = static_cast<uint8_t>(sizeClass);
  header->blocks = static_cast<uint8_t>(blocks);
  header->used = 0;
  header->free = (blocks == 64) ? ~uint64_t{0} : ((uint64_t{1} << blocks) - 1);
  link(page, *header);

  StorePages.fetch_add(1, std::memory_order_relaxed);
  return page;
}

// Whether a page is all zeroes, read as words since pages are aligned and this runs on every page a
// sweep examines.
bool allZero(const void *page) {
  auto *words = static_cast<const uint64_t *>(page);
  for (size_t at = 0; at < kPageSize / sizeof(*words); ++at) {
    if (words[at]) {
      return false;
    }
  }

  return true;
}
} // namespace

CompressedHandle compressPage(const void *page, bool *incompressible) {
  if (incompressible) {
    *incompressible = false;
  }

  if (allZero(page)) {
    // No block at all. Fresh anonymous pages and calloc'd memory are all zeroes, and storing a
    // block to say so would waste space.
    CompressedPages.fetch_add(1, std::memory_order_relaxed);
    Compressions.fetch_add(1, std::memory_order_relaxed);
    return kZeroHandle | stampNow();
  }

  // All under the lock because the compression buffer is shared. The page is compressed into the
  // buffer rather than its final block because the class depends on the compressed length.
  Spinlock::Region lock(StoreLock);

  auto length = lz4Compress(static_cast<const uint8_t *>(page), kPageSize, Working.block,
                            sizeof(Working.block), Working.table);
  if (!length) {
    Incompressible.fetch_add(1, std::memory_order_relaxed);
    if (incompressible) {
      *incompressible = true;
    }
    return 0;
  }

  auto sizeClass = (length + kLengthPrefix + kGranularity - 1) / kGranularity;

  auto store = Partial[sizeClass];
  if (!store) {
    store = growClass(sizeClass);
    if (!store) {
      return 0;
    }
  }

  auto *header = headerOf(store);
  auto index = static_cast<size_t>(__builtin_ctzll(header->free));
  header->free &= ~(uint64_t{1} << index);
  ++header->used;

  // A full page leaves the list so the next store does not look at it first.
  if (header->used == header->blocks) {
    unlink(store, *header);
  }

  auto *into = blockAt(store, sizeClass, index);
  auto stamp = stampNow();
  into[0] = static_cast<uint8_t>(length);
  into[1] = static_cast<uint8_t>(length >> 8);
  into[2] = static_cast<uint8_t>(stamp);
  into[3] = static_cast<uint8_t>(stamp >> 8);
  memcpy(into + kLengthPrefix, Working.block, length);

  CompressedPages.fetch_add(1, std::memory_order_relaxed);
  Compressions.fetch_add(1, std::memory_order_relaxed);
  return handleFor(store, index);
}

void expandCompressedPage(CompressedHandle handle, void *page) {
  if (isZero(handle)) {
    countDecompression(static_cast<uint16_t>(handle));
    memset(page, 0, kPageSize);
    return;
  }

  auto store = pageOf(handle);
  auto *header = headerOf(store);
  auto *from = blockAt(store, header->sizeClass, indexOf(handle));
  size_t length = static_cast<size_t>(from[0]) | (static_cast<size_t>(from[1]) << 8);
  countDecompression(static_cast<uint16_t>(from[2] | (from[3] << 8)));

  // No lock: a block is written once before its handle exists and freed only once nothing refers to
  // it, so its bytes cannot change during expansion. The entry or slot holding the handle
  // guarantees that.
  if (!lz4Expand(from + kLengthPrefix, length, static_cast<uint8_t *>(page), kPageSize)) {
    // Unlike DesktopFs's expand failures, this panics. Those bytes came from a disk, which can be
    // corrupt; these were written by this kernel into memory nothing else can reach, so a failure
    // is the kernel disagreeing with itself.
    panic("A compressed page would not expand");
  }
}

void releaseCompressedPage(CompressedHandle handle) {
  if (!handle) {
    return;
  }

  CompressedPages.fetch_sub(1, std::memory_order_relaxed);

  if (isZero(handle)) {
    return;
  }

  auto store = pageOf(handle);
  auto index = indexOf(handle);

  {
    Spinlock::Region lock(StoreLock);

    auto *header = headerOf(store);
    if (header->free & (uint64_t{1} << index)) {
      panic("A compressed page was released twice");
    }

    // Relink a previously full page before setting the bit, so it is findable once it has room.
    if (header->used == header->blocks) {
      link(store, *header);
    }

    header->free |= uint64_t{1} << index;
    if (--header->used) {
      return;
    }

    unlink(store, *header);
  }

  // Outside the lock: the allocator is never called under this lock except where necessary, and
  // freeing a page does not need to be.
  freePage(store);
  StorePages.fetch_sub(1, std::memory_order_relaxed);
}

size_t compressedBlockBytes(CompressedHandle handle) {
  if (!handle || isZero(handle)) {
    return 0;
  }

  // No lock: a store page's class is written when the page is allocated and not changed until it is
  // freed, which cannot happen while a handle refers to one of its blocks.
  return blockSizeOf(headerOf(pageOf(handle))->sizeClass);
}

uint64_t compressedPageCount() { return CompressedPages.load(std::memory_order_relaxed); }

uint64_t compressedStorePages() { return StorePages.load(std::memory_order_relaxed); }

uint64_t compressionCount() { return Compressions.load(std::memory_order_relaxed); }

uint64_t decompressionCount() { return Decompressions.load(std::memory_order_relaxed); }

uint64_t quickDecompressionCount() { return QuickDecompressions.load(std::memory_order_relaxed); }

uint64_t incompressibleCount() { return Incompressible.load(std::memory_order_relaxed); }

void startCompressionClock() { ClockRunning.store(true, std::memory_order_relaxed); }
} // namespace desktop::kernel
