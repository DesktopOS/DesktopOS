/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compressed page store self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/compress.h>
#include <kernel/pageset.h>
#include <kernel/user_tables.h>
#include <kernel/user_walk.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

// Enough pages of each shape to fill a store page of the smallest class and spill into a second,
// which exercises the partial list beyond its first page.
constexpr size_t kPagesPerShape = 70;

// A scratch page from the allocator rather than the stack: the kernel stack is four pages and this
// test needs two pages at a time.
class Scratch {
public:
  Scratch() : page_(allocatePage(false)) {}
  ~Scratch() { freePage(page_); }

  uint8_t *bytes() const { return static_cast<uint8_t *>(physicalAddressToVirtual(page_)); }

private:
  physaddr_t page_;
};

// Fills a page with contents determined by `seed` alone, so results can be checked without keeping
// a copy.
//
// `kind` selects compressibility: runs compress very well, a counting pattern compresses well, and
// noise does not compress and must be refused by the store.
void fill(uint8_t *page, unsigned kind, uint64_t seed) {
  switch (kind) {
  case 0:
    for (size_t at = 0; at < kPageSize; ++at) {
      page[at] = static_cast<uint8_t>((at / 64) + seed);
    }
    break;

  case 1:
    for (size_t at = 0; at < kPageSize; ++at) {
      page[at] = static_cast<uint8_t>(at + seed);
    }
    break;

  default: {
    auto state = seed * 6364136223846793005u + 1442695040888963407u;
    for (size_t at = 0; at < kPageSize; ++at) {
      state = state * 6364136223846793005u + 1442695040888963407u;
      page[at] = static_cast<uint8_t>(state >> 56);
    }
    break;
  }
  }
}

bool same(const uint8_t *left, const uint8_t *right) {
  for (size_t at = 0; at < kPageSize; ++at) {
    if (left[at] != right[at]) {
      return false;
    }
  }

  return true;
}

// nextUserPage finds an address space's pages in order and then its end, whichever level the tables
// between them are missing at. A missing entry of the root skips 512 GB at once, which a sweep of a
// reservation as large as V8's does.
void findsPagesPastMissingTables() {
  UserTables tables(createUserAddressSpace(), false);
  if (nextUserPage(tables.root, 0, kUserMappingLimit) != kUserMappingLimit) {
    panic("An address space with nothing mapped has a page to compress");
  }

  // Reaching these in turn skips missing tables at every level, and before the last a missing entry
  // of the root.
  const uintptr_t pages[] = {kPageSize, levelSpan(2), levelSpan(3), levelSpan(4),
                             4 * levelSpan(4) - kPageSize};
  for (auto page : pages) {
    allocateUserPages(tables, reinterpret_cast<void *>(page), kPageSize,
                      MemoryPermissions::kReadWrite);
  }

  uintptr_t from = 0;
  for (auto page : pages) {
    if (nextUserPage(tables.root, from, kUserMappingLimit) != page) {
      panic("A sweep would miss a page past a missing table");
    }
    from = page + kPageSize;
  }

  if (nextUserPage(tables.root, from, kUserMappingLimit) != kUserMappingLimit) {
    panic("A sweep would find a page past an address space's last");
  }

  destroyUserAddressSpace(tables.root);
}
} // namespace

// Runs once, from initializeMemory. The key assertion is the last one: every page the store took
// has been returned. A leaking store would pass every round trip and only show up much later as a
// machine running out of memory.
void compressSelfTest() {
  // The entry encoding is checked here rather than in arch/pte.h: the static_asserts there read
  // back the union member their constructor wrote, but a compressed entry is written through one
  // member and read through two others, which a constant expression cannot do.
  //
  // Setting every bit of the handle catches a field declared too narrow, and the copied bit is
  // checked both ways because freeCopiedUserPages depends on it.
  constexpr uint64_t kEveryBit = (uint64_t{1} << kCompressedHandleBits) - 1;
  for (auto copied : {false, true}) {
    auto entry = Pte::compressedPage(kEveryBit, copied);
    if (!entry.compressed() || entry.present() || entry.protectedPage() || entry.reserved() ||
        entry.invalid()) {
      panic("A compressed page table entry is not distinct from the other kinds");
    }

    if ((entry.compressedHandle() != kEveryBit) || (entry.copied() != copied)) {
      panic("A compressed page table entry did not carry what it was given");
    }
  }

  // The handle must fit in an entry. The store determines handle width, and the entry has the least
  // room, so the check runs in this direction.
  static_assert(kCompressedHandleBits <= 36);

  if (compressedPageCount() || compressedStorePages()) {
    panic("The compressed page store was not empty before its own test");
  }

  Scratch source;
  Scratch back;

  // Measured after allocating the scratch pages above, so the final check measures the store and
  // not this test's own memory.
  auto freeBefore = freePageCount();

  // A page of zeroes costs no block, which is worth a separate state: fresh anonymous pages and
  // calloc'd memory are like this.
  memset(source.bytes(), 0, kPageSize);
  auto zero = compressPage(source.bytes());
  if (!zero) {
    panic("The compressed page store refused a page of zeroes");
  }

  if (compressedStorePages()) {
    panic("The compressed page store took a page to hold no bytes");
  }

  memset(back.bytes(), 0xcc, kPageSize);
  expandCompressedPage(zero, back.bytes());
  if (!same(source.bytes(), back.bytes())) {
    panic("The compressed page store lost a page of zeroes");
  }

  releaseCompressedPage(zero);

  // Noise must be refused: a page that does not compress well enough would cost a whole store page
  // to hold, saving nothing and costing a decompression on every touch.
  fill(source.bytes(), 2, 1);
  if (compressPage(source.bytes())) {
    panic("The compressed page store took a page that does not compress");
  }

  // Then the two compressible shapes, all held at once so the store has to grow, allocate from more
  // than one page per class, and keep every block separate.
  CompressedHandle handles[2][kPagesPerShape];

  for (unsigned kind = 0; kind < 2; ++kind) {
    for (size_t at = 0; at < kPagesPerShape; ++at) {
      fill(source.bytes(), kind, at);
      handles[kind][at] = compressPage(source.bytes());
      if (!handles[kind][at]) {
        panic("The compressed page store refused a page that compresses");
      }
    }
  }

  if (compressedPageCount() != 2 * kPagesPerShape) {
    panic("The compressed page store miscounted what it holds");
  }

  // Read every page back and compare, which catches two handles referring to one block (the counts
  // would all be right and the contents wrong).
  for (unsigned kind = 0; kind < 2; ++kind) {
    for (size_t at = 0; at < kPagesPerShape; ++at) {
      fill(source.bytes(), kind, at);
      memset(back.bytes(), 0xcc, kPageSize);
      expandCompressedPage(handles[kind][at], back.bytes());
      if (!same(source.bytes(), back.bytes())) {
        panic("The compressed page store handed back a page that was not the one stored");
      }
    }
  }

  // The store is only worthwhile if a store page holds more than a page's worth of data, which is
  // why the largest class is the largest that fits twice.
  auto held = compressedPageCount();
  auto spent = compressedStorePages();
  if (spent >= held) {
    panic("The compressed page store spent more pages than it saved");
  }

  // Freed from the middle outward, so a page goes from full to partial to empty and leaves its
  // class's list from somewhere other than the head.
  for (unsigned kind = 0; kind < 2; ++kind) {
    for (size_t at = 1; at < kPagesPerShape; at += 2) {
      releaseCompressedPage(handles[kind][at]);
    }
  }

  // The remaining pages must be unchanged, showing that freeing a block did not disturb its
  // neighbours.
  for (unsigned kind = 0; kind < 2; ++kind) {
    for (size_t at = 0; at < kPagesPerShape; at += 2) {
      fill(source.bytes(), kind, at);
      memset(back.bytes(), 0xcc, kPageSize);
      expandCompressedPage(handles[kind][at], back.bytes());
      if (!same(source.bytes(), back.bytes())) {
        panic("Releasing a compressed page disturbed the ones beside it");
      }

      releaseCompressedPage(handles[kind][at]);
    }
  }

  if (compressedPageCount() || compressedStorePages()) {
    panic("The compressed page store kept something after everything was released");
  }

  if (freePageCount() != freeBefore) {
    panic("The compressed page store lost pages");
  }

  findsPagesPastMissingTables();
  if (freePageCount() != freeBefore) {
    panic("Destroying an address space lost pages");
  }

  // The same check for a pageset compressed and then destroyed, the only thing that puts pages into
  // the store on its own. Checked here rather than on the running system, where the sweep keeps
  // running while the count is read, so the before and after would race.
  {
    constexpr size_t kPagesetPages = 32;
    constexpr size_t kExtent = kPagesetPages * kPageSize;

    auto pageset = Pageset::createAnonymous(kExtent);
    pageset->allocate(0, kExtent);

    // Produce and fill each page, since untouched pages cannot be compressed.
    for (size_t at = 0; at < kExtent; at += kPageSize) {
      auto page = pageset->fault(at, true, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        panic("A pageset would not produce a page for the compression test");
      }

      fill(static_cast<uint8_t *>(physicalAddressToVirtual(page.physical)), 0, at / kPageSize);
    }

    if (pageset->compressSome(kPagesetPages) != kPagesetPages) {
      panic("A pageset would not compress every page of itself");
    }

    // Read back through the fault path, where a slot holding a handle becomes a page again. Only
    // half, so the destructor below still has compressed pages to free.
    for (size_t at = 0; at < kExtent / 2; at += kPageSize) {
      auto page = pageset->fault(at, false, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        panic("A compressed pageset would not produce its page again");
      }

      fill(source.bytes(), 0, at / kPageSize);
      if (!same(source.bytes(), static_cast<uint8_t *>(physicalAddressToVirtual(page.physical)))) {
        panic("A compressed pageset produced a page that was not the one stored");
      }
    }

    if (compressedPageCount() != kPagesetPages / 2) {
      panic("Expanding a compressed page did not give its block back");
    }
  }

  if (compressedPageCount() || compressedStorePages()) {
    panic("Destroying a compressed pageset left its blocks behind");
  }

  if (freePageCount() != freeBefore) {
    panic("Destroying a compressed pageset lost pages");
  }

  // Discarding, which an in-memory file shrinking does: a present page and a compressed one both
  // give their memory back while the pageset lives, and both read as zeroes afterwards.
  {
    constexpr size_t kPagesetPages = 4;
    constexpr size_t kExtent = kPagesetPages * kPageSize;

    auto pageset = Pageset::createAnonymous(kExtent);
    pageset->allocate(0, kExtent);

    for (size_t at = 0; at < kExtent; at += kPageSize) {
      auto page = pageset->fault(at, true, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        panic("A pageset would not produce a page for the discard test");
      }

      fill(static_cast<uint8_t *>(physicalAddressToVirtual(page.physical)), 0, at / kPageSize);
    }

    if (pageset->compressSome(kPagesetPages) != kPagesetPages) {
      panic("A pageset would not compress every page for the discard test");
    }

    // The first page present again and the second still compressed, so one discard covers both.
    if (pageset->fault(0, false, false).kind != PagesetFault::Kind::kReady) {
      panic("A compressed page would not expand for the discard test");
    }

    // A present page that was emptied but not freed fails the count after the pageset is gone, and
    // one that was not emptied fails the zero check below.
    pageset->discard(0, 2 * kPageSize);

    if (compressedPageCount() != kPagesetPages - 2) {
      panic("Discarding a compressed page did not give its block back");
    }

    for (size_t at = 0; at < 2 * kPageSize; at += kPageSize) {
      auto page = pageset->fault(at, false, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        panic("A discarded page was not produced again");
      }

      const auto *bytes = static_cast<const uint8_t *>(physicalAddressToVirtual(page.physical));
      for (size_t index = 0; index < kPageSize; ++index) {
        if (bytes[index]) {
          panic("A discarded page kept its contents");
        }
      }
    }

    // Untouched by the discard, and still what was stored.
    auto kept = pageset->fault(3 * kPageSize, false, false);
    fill(source.bytes(), 0, 3);
    if ((kept.kind != PagesetFault::Kind::kReady) ||
        !same(source.bytes(), static_cast<uint8_t *>(physicalAddressToVirtual(kept.physical)))) {
      panic("Discarding part of a pageset disturbed a page outside it");
    }
  }

  if (compressedPageCount() || compressedStorePages()) {
    panic("A discarded pageset left blocks behind");
  }

  if (freePageCount() != freeBefore) {
    panic("A discarded pageset lost pages");
  }

  DbgPrintf("Compressed page store self test passed; held %llu page(s) in %llu",
            static_cast<unsigned long long>(held), static_cast<unsigned long long>(spent));
}
} // namespace desktop::kernel
#endif
