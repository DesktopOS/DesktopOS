/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compressed page store self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/compress.h>
#include <kernel/pageset.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

// Enough pages of each shape to fill a store page of the smallest class and spill into a second,
// which is what exercises the partial list rather than only the first page of it.
constexpr size_t kPagesPerShape = 70;

// A scratch page, taken from the allocator rather than the stack: the kernel stack is four pages
// and this test wants two whole ones at a time.
class Scratch {
public:
  Scratch() : page_(allocatePage(false)) {}
  ~Scratch() { freePage(page_); }

  uint8_t *bytes() const { return static_cast<uint8_t *>(physicalAddressToVirtual(page_)); }

private:
  physaddr_t page_;
};

// A page whose contents are decided by `seed` alone, so that what came back can be checked against
// what went in without keeping a copy of it.
//
// `kind` picks how compressible it is: runs compress hard, counting compresses well, and noise
// does not compress at all and is what the store has to refuse.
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
} // namespace

// Runs once, from initializeMemory. What it is really asserting is the last line: every page the
// store took has gone back. A store that leaked a page would pass every round trip above and be
// found only by a machine that ran out of memory a long time later.
void compressSelfTest() {
  // The entry encoding, pinned here rather than beside itself. Every static_assert in arch/pte.h
  // reads back the same union member its constructor wrote; a compressed entry is written through
  // one member and read through two others, which is not something a constant expression may do.
  //
  // Every bit of the handle field set, which is what catches a field declared too narrow, and the
  // copied bit both ways, which is what freeCopiedUserPages depends on.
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

  // And that a handle really does fit in one. The store is what decides how wide a handle is; the
  // entry is what has the least room for it, so this is the direction the check has to run.
  static_assert(kCompressedHandleBits <= 36);

  if (compressedPageCount() || compressedStorePages()) {
    panic("The compressed page store was not empty before its own test");
  }

  Scratch source;
  Scratch back;

  // After the two pages above, so that what the last check measures is the store and not this
  // test's own working memory, which is still held when it runs.
  auto freeBefore = freePageCount();

  // A page of zeroes costs no block at all, which is the case worth having a state for: it is what
  // a fresh anonymous page is, and what calloc leaves behind.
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

  // Noise is what the store has to refuse: a page that will not compress small enough is one that
  // would cost a whole store page to hold a page, which saves nothing and costs a decompression
  // every time it is touched.
  fill(source.bytes(), 2, 1);
  if (compressPage(source.bytes())) {
    panic("The compressed page store took a page that does not compress");
  }

  // Then the two shapes that do, held all at once so that the store has to grow, hand out from
  // more than one page of a class, and keep every one of them straight.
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

  // Every page read back and compared, which is what catches two handles naming one block. A store
  // that overlapped them would have every count right and every page wrong.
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

  // The store is worth having only if a store page holds more than one page's worth, which is the
  // whole of why the largest class is the largest that fits twice.
  auto held = compressedPageCount();
  auto spent = compressedStorePages();
  if (spent >= held) {
    panic("The compressed page store spent more pages than it saved");
  }

  // Freed from the middle outwards, so that a page goes from full to partial and back to empty and
  // has to leave its class's list from somewhere other than the head.
  for (unsigned kind = 0; kind < 2; ++kind) {
    for (size_t at = 1; at < kPagesPerShape; at += 2) {
      releaseCompressedPage(handles[kind][at]);
    }
  }

  // What is left must still be exactly what it was, which is what says freeing a block did not
  // disturb its neighbours.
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

  // And the same question of the one thing that puts pages into the store on its own: a pageset,
  // compressed and then destroyed. It is asked here rather than on the running system because
  // there the sweep is still going while the answer is being read, so what the count does either
  // side of a handle closing is a race and not a measurement.
  {
    constexpr size_t kPagesetPages = 32;
    constexpr size_t kExtent = kPagesetPages * kPageSize;

    auto pageset = Pageset::createAnonymous(kExtent);
    pageset->allocate(0, kExtent);

    // Produced and filled, because a page nothing has touched is not there to compress.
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

    // Read back through the fault path, which is where a slot holding a handle becomes a page
    // again. Half of them, so that the destructor below still has something to give back.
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

  DbgPrintf("Compressed page store self test passed; held %llu page(s) in %llu",
            static_cast<unsigned long long>(held), static_cast<unsigned long long>(spent));
}
} // namespace desktop::kernel
#endif
