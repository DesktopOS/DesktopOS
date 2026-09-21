/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pageset self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/pageset.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

// An address no machine this runs on has memory at. Sixteen terabytes: past anything the page
// database covers, and inside the physical address width of both architectures, so it is a hole
// rather than a value the arithmetic below would refuse.
constexpr physaddr_t kNotMemory = physaddr_t{1} << 44;

uint64_t freePages() {
  uint64_t total = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    total += Regions[i].freePages;
  }

  return total;
}

// One contiguous pageset, checked for the three things a device needs of it: the pages are where it
// was told, they follow one another, and they are aligned to their own extent.
void checkContiguous(size_t size, physaddr_t limit) {
  auto pageset = Pageset::createContiguous(size, limit);
  auto base = pageset->address();
  auto extent = pageset->getSize();

  if (base % extent) {
    panic("A contiguous pageset is not aligned to its own extent");
  }

  if ((limit != kNoAddressLimit) && (base + extent > limit)) {
    panic("A contiguous pageset ignored the address limit it was given");
  }

  if (!pageset->directMapped()) {
    panic("A contiguous pageset says the direct map does not reach it");
  }

  // Every page, not just the first and last: a producePage that lost its index would still get
  // both ends right. Written through as well as read, because pages that overlap another
  // allocation is the failure this is here to catch.
  for (uint64_t offset = 0; offset < extent; offset += kPageSize) {
    auto fault = pageset->fault(offset, false);
    if ((fault.kind != PagesetFault::Kind::kReady) || (fault.physical != base + offset)) {
      panic("A contiguous pageset is not contiguous");
    }

    auto memory = static_cast<uint8_t *>(physicalAddressToVirtual(fault.physical));
    if (*memory) {
      panic("A contiguous pageset handed out a page that was not cleared");
    }

    *memory = 0xd7;
  }
}

// A scattered pageset is one ordinary allocation per logical page. The list a driver receives has
// to describe the same order faulting the pageset sees, and sorting that order must not lose or
// duplicate a frame.
void checkScatter(size_t size, physaddr_t limit) {
  std::vector<physaddr_t> addresses;
  auto pageset = Pageset::createScatter(size, limit, addresses);
  auto extent = pageset->getSize();

  if ((extent < size) || (extent % kPageSize) || (addresses.size() != extent / kPageSize) ||
      !pageset->directMapped()) {
    panic("A scattered pageset has the wrong shape");
  }

  for (size_t i = 0; i < addresses.size(); ++i) {
    auto address = addresses[i];
    if ((address % kPageSize) || ((limit != kNoAddressLimit) && (address + kPageSize > limit)) ||
        (i && (address <= addresses[i - 1]))) {
      panic("A scattered pageset returned an invalid physical page list");
    }

    auto fault = pageset->fault(i * kPageSize, false);
    if ((fault.kind != PagesetFault::Kind::kReady) || (fault.physical != address)) {
      // Both addresses, because which bits differ is the whole diagnosis: a frame that comes back
      // with its top half missing is a mask that was built from a 32-bit type, which is what this
      // test found in frameOf. The message alone does not distinguish that from a lost page.
      DbgPrintf("Page %zu of %zu is listed at %012lx and faults to %012lx", i, addresses.size(),
                address, fault.physical);
      panic("A scattered pageset's physical list does not match its logical pages");
    }

    auto memory = static_cast<uint8_t *>(physicalAddressToVirtual(address));
    if (*memory) {
      panic("A scattered pageset handed out a page that was not cleared");
    }
    *memory = 0xd7;
  }
}
} // namespace

// What user mode cannot reach, checked here instead.
//
// pagesetCreateContiguous stands behind the same gate pagesetCreatePhysical does, and a pageset
// over memory that is not RAM cannot be made by an ordinary program at all -- so neither the
// allocation below nor the answer directMapped gives for a device aperture has a caller in
// apps/testsuite that could ask for it. What the suite does check is the other side: that a
// mapping asking for a cache attribute over pages the direct map reaches is refused.
void pagesetSelfTest() {
  // One before the count is taken, because making the first pageset can grow the kernel's own pool
  // by a page that is never given back -- which is the pool doing its job and not a leak, but is
  // indistinguishable from one in a count of free pages.
  checkContiguous(kPageSize, kNoAddressLimit);
  checkScatter(kPageSize, kNoAddressLimit);

  auto before = freePages();

  // One page, a size that rounds up to a block larger than it asked for, and the largest block the
  // allocator will hand out in one piece.
  checkContiguous(kPageSize, kNoAddressLimit);
  checkContiguous(size_t{5} * kPageSize, kNoAddressLimit);
  checkContiguous(bytesInOrder(kMaxAllocationOrder), kNoAddressLimit);
  checkScatter(size_t{5} * kPageSize + 1, kNoAddressLimit);

  // Below four gigabytes, which is where the regions are cut so that this bound is exact rather
  // than a search.
  checkContiguous(size_t{2} * kPageSize, physaddr_t{1} << 32);
  checkScatter(size_t{3} * kPageSize, physaddr_t{1} << 32);

  // Every one of those went out of scope with its last reference, so the allocator has all of it
  // back. This is the check that says the destructor gives up the whole block and not one page.
  if (freePages() != before) {
    panic("A device pageset did not give its pages back");
  }

  // Past the allocator's largest block is refused rather than a panic from inside it.
  auto refused = false;
  try {
    Pageset::createContiguous(bytesInOrder(kMaxAllocationOrder) + kPageSize, kNoAddressLimit);
  } catch (const std::exception &) {
    refused = true;
  }

  if (!refused) {
    panic("A contiguous pageset larger than one block was not refused");
  }

  // And the discriminator the mapping rules are built on. An anonymous pageset is RAM, a physical
  // pageset over RAM is RAM whatever it is called, and one over an address the page database does
  // not cover is the only kind a mapping may name a cache attribute for.
  if (!Pageset::createAnonymous(kPageSize)->directMapped()) {
    panic("An anonymous pageset says the direct map does not reach it");
  }

  // A page from the allocator, which is RAM by definition. Freed after the pageset is gone, because
  // a physical pageset does not own what it describes and would not have released it.
  auto page = allocatePage(false);
  auto reachable = Pageset::createPhysical(page, kPageSize)->directMapped();
  freePage(page);

  if (!reachable) {
    panic("A physical pageset over RAM says the direct map does not reach it");
  }

  if (Pageset::createPhysical(kNotMemory, kPageSize)->directMapped()) {
    panic("A physical pageset over a hole says the direct map reaches it");
  }

  auto view = Pageset::createPhysicalView(kNotMemory, kPageSize, MemoryCache::kWriteCombining);
  if (!view->allowsCache(MemoryCache::kWriteCombining) ||
      view->allowsCache(MemoryCache::kWriteBack)) {
    panic("A physical view did not retain its cache mode");
  }
  view->revokeAll();
  auto fault = view->fault(0, false);
  if ((fault.kind != PagesetFault::Kind::kFailed) || (fault.error != SystemCallError::kCanceled)) {
    panic("A revoked physical view remained accessible");
  }
}
} // namespace desktop::kernel
#endif
