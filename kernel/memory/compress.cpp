/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compressed page store
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <desktop/lz4.h>
#include <kernel/compress.h>

// A store of variable length blocks, made out of whole pages and reached through the direct map.
//
// The shape is the physical allocator's, one level down: a page carries the description of what is
// in it, so a block's address alone says which size class it belongs to and there is no side table
// to keep in step. See kernel/memory/compression.md.
namespace desktop::kernel {
namespace {

// A block is a multiple of this. Fine enough that a page compressing to a little over a boundary
// does not waste much, coarse enough that the class number fits beside the block index in a handle.
constexpr size_t kGranularity = 64;

// The description at the front of every store page, which is what makes a block self-identifying.
// Sized to the granularity so that the blocks after it stay aligned to it.
constexpr size_t kHeaderSize = 64;

constexpr size_t kUsableBytes = kPageSize - kHeaderSize;

// The largest class, and the one number in this file that is derived rather than chosen.
//
// A store page holds floor(kUsableBytes / size) blocks, so **the compression ratio of a class is
// exactly the number of blocks in its page**. A class whose page holds one block stores a page in a
// page: it saves nothing at all and costs a decompression every time the page is touched. So the
// largest class worth having is the largest one that fits twice, which at this granularity is
// 1984 bytes -- and no store page anywhere ever holds less than two pages' worth.
//
// A page that will not compress to this is left uncompressed, which costs nothing.
constexpr size_t kMaxClass = (kUsableBytes / 2) / kGranularity;
constexpr size_t kMaxBlock = kMaxClass * kGranularity;
static_assert(kMaxBlock == 1984);

// Every block carries its own compressed length, because a decompressor cannot be told how far to
// read by a block size that has been rounded up.
constexpr size_t kLengthPrefix = 2;
constexpr size_t kMaxCompressed = kMaxBlock - kLengthPrefix;

// The most blocks any page holds, which is the smallest class's count and what bounds the bitmap.
constexpr size_t kMaxBlocks = kUsableBytes / kGranularity;
static_assert(kMaxBlocks <= 64);

// Where a handle keeps each part of itself.
constexpr unsigned kIndexBits = 6;
constexpr CompressedHandle kIndexMask = (CompressedHandle{1} << kIndexBits) - 1;
constexpr unsigned kZeroBit = 35;
constexpr CompressedHandle kZeroHandle = CompressedHandle{1} << kZeroBit;
static_assert(kMaxBlocks <= (kIndexMask + 1));

struct StorePage {
  uint8_t sizeClass;
  uint8_t blocks;
  uint8_t used;
  uint64_t free;

  // The class's list of pages with room left, threaded through the pages themselves rather than
  // through anything the store has to allocate. Doubly linked for the reason the physical
  // allocator's free lists are: a page that fills up has to come out of the middle of the list,
  // and a walk to find what points at it would be the cost of every store.
  physaddr_t next;
  physaddr_t previous;
};

static_assert(sizeof(StorePage) <= kHeaderSize);

Spinlock StoreLock;

// One list head per class, and nothing for class zero.
physaddr_t Partial[kMaxClass + 1];

// The compressor's working memory, which is eight kilobytes of match table and two of output.
//
// Here rather than on the stack, which is four pages with a guard page under it: ten kilobytes in
// one frame would leave a fault's own frames to fit in the rest, and the first thing to run off
// the end would be the page fault handler. Here rather than allocated, because the store is
// reached from the fault path and from under a spinlock, where there is nothing to ask.
//
// It makes compression one at a time across the machine, which is what it already is -- the sweep
// is a single thread. What it costs is that a fault releasing a block on another processor spins
// for the length of a compression, which is microseconds. A second thread compressing is what
// would make this a per-processor buffer instead.
struct Scratch {
  Lz4Table table;
  uint8_t block[kMaxCompressed];
};

Scratch Working;

std::atomic<uint64_t> CompressedPages;
std::atomic<uint64_t> StorePages;

// How many pages have been expanded back out of the store since boot.
//
// Kept for the reason faultReclaims is: a fault that expands a page and carries on looks exactly
// like one that never wanted for memory, so without a count there is nothing to tell a machine
// whose faults are paying for compression from one that is comfortable. It is also the number that
// says whether the clock is picking pages that were in use -- see kernel/memory/compression.md.
std::atomic<uint64_t> Decompressions;

// Whether the sweep compresses at all. On, and turned off only by a boot that asked for it -- which
// exists so that the same workload can be run both ways and the difference read off, which is the
// only way to know whether this is paying for itself on a given machine.
//
// Nothing expands differently when it is off: pages already in the store still come back when they
// are touched, because a page that could not be reached would be a page that was lost.
std::atomic<bool> Enabled = true;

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

// Takes a page out of its class's list. Called with StoreLock held.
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

// And puts one at the front of it, which is where the next store looks. Called with StoreLock held.
void link(physaddr_t page, StorePage &header) {
  header.previous = 0;
  header.next = Partial[header.sizeClass];
  if (header.next) {
    headerOf(header.next)->previous = page;
  }

  Partial[header.sizeClass] = page;
}

// A page of the class, freshly taken from the allocator, or zero when there was none to be had.
// Called with StoreLock held.
physaddr_t growClass(size_t sizeClass) {
  physaddr_t page = 0;

  try {
    // Not zeroed. Every byte of it that anything reads is written by a store first, and the blocks
    // are handed out from a bitmap rather than from whatever the page happened to contain.
    page = allocatePage(false);
  } catch (const OutOfMemoryException &) {
    // The one place a shortage is answered rather than reported. A caller of compressPage is part
    // way through taking an address space's entries down and has a page in its hand that it must
    // not lose, so the only answer it can act on is "not stored".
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

// Whether a page holds nothing but zeroes, read as words because a page is aligned and this runs
// on every page the sweep looks at.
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

CompressedHandle compressPage(const void *page) {
  if (allZero(page)) {
    // No block at all. A page of zeroes is what a fresh anonymous page is and what calloc leaves
    // behind, and storing twenty-six bytes to say so would be storing something.
    CompressedPages.fetch_add(1, std::memory_order_relaxed);
    return kZeroHandle;
  }

  // The whole of this under the lock, because the buffer it compresses into is shared. Compressed
  // somewhere other than its final block because the class cannot be chosen until the length is
  // known, and a block that turned out too large would have to be handed back again.
  Spinlock::Region lock(StoreLock);

  auto length = lz4Compress(static_cast<const uint8_t *>(page), kPageSize, Working.block,
                            sizeof(Working.block), Working.table);
  if (!length) {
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

  // Off the list, because a page with no room left is one the next store must not look at first.
  if (header->used == header->blocks) {
    unlink(store, *header);
  }

  auto *into = blockAt(store, sizeClass, index);
  into[0] = static_cast<uint8_t>(length);
  into[1] = static_cast<uint8_t>(length >> 8);
  memcpy(into + kLengthPrefix, Working.block, length);

  CompressedPages.fetch_add(1, std::memory_order_relaxed);
  return handleFor(store, index);
}

void expandCompressedPage(CompressedHandle handle, void *page) {
  Decompressions.fetch_add(1, std::memory_order_relaxed);

  if (handle == kZeroHandle) {
    memset(page, 0, kPageSize);
    return;
  }

  auto store = pageOf(handle);
  auto *header = headerOf(store);
  auto *from = blockAt(store, header->sizeClass, indexOf(handle));
  size_t length = static_cast<size_t>(from[0]) | (static_cast<size_t>(from[1]) << 8);

  // No lock. A block is written once, before its handle exists, and freed only after nothing names
  // it any more, so the bytes cannot move while a handle is being expanded -- and the page table
  // entry or slot the handle came out of is what keeps that true.
  if (!lz4Expand(from + kLengthPrefix, length, static_cast<uint8_t *>(page), kPageSize)) {
    // Not the answer DesktopFs gives its own expand failures, and deliberately. Those bytes came
    // off a disk and a corrupt volume is a thing that happens; these were written by this kernel's
    // compressor into memory nothing outside can reach, so this is the kernel disagreeing with
    // itself and there is nothing to report it to.
    panic("A compressed page would not expand");
  }
}

void releaseCompressedPage(CompressedHandle handle) {
  if (!handle) {
    return;
  }

  CompressedPages.fetch_sub(1, std::memory_order_relaxed);

  if (handle == kZeroHandle) {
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

    // Back onto the list before the bit is set, so that a page which was full is reachable again
    // by the time it has room.
    if (header->used == header->blocks) {
      link(store, *header);
    }

    header->free |= uint64_t{1} << index;
    if (--header->used) {
      return;
    }

    unlink(store, *header);
  }

  // Outside the lock, because the allocator is reached under this one everywhere else and giving a
  // page back is the one call here that does not have to be.
  freePage(store);
  StorePages.fetch_sub(1, std::memory_order_relaxed);
}

size_t compressedBlockBytes(CompressedHandle handle) {
  if (!handle || (handle == kZeroHandle)) {
    return 0;
  }

  // No lock. The class of a store page is written when the page is taken and not touched again
  // until it is given back, which cannot happen while a handle still names a block on it.
  return blockSizeOf(headerOf(pageOf(handle))->sizeClass);
}

uint64_t compressedPageCount() { return CompressedPages.load(std::memory_order_relaxed); }

uint64_t compressedStorePages() { return StorePages.load(std::memory_order_relaxed); }

uint64_t decompressionCount() { return Decompressions.load(std::memory_order_relaxed); }

bool compressionEnabled() { return Enabled.load(std::memory_order_relaxed); }

bool setCompressionEnabled(bool wanted) {
  return Enabled.exchange(wanted, std::memory_order_relaxed);
}
} // namespace desktop::kernel
