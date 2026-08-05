/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

#include <internal/pageset.h>
#include <limits>
#include <utility>

namespace desktop::kernel {

Pageset::Pageset(size_t size) : size_(size) { initializationComplete(); }

void Pageset::allocate(size_t offset, size_t size) {
  if (offset % kPageSize) {
    throw InvalidParameterException();
  }

  auto rounded = roundSize(size);

  // Arranged so that neither comparison can wrap, which a request larger than the whole pageset
  // would otherwise do.
  if ((offset >= size_) || (rounded > size_ - offset)) {
    throw OutOfBoundsException();
  }

  // The whole range was found to be inside the pageset before anything is claimed, and claiming a
  // page cannot fail, so there is no half-done state for a caller to be left in.
  claim(offset / kPageSize, rounded / kPageSize);
}

physaddr_t Pageset::fault(size_t offset) {
  // A mapping cannot reach past the end of what it maps, so this is the check that says a bug
  // somewhere else produces no page rather than reading off the end of the pageset.
  if (offset >= size_) {
    return 0;
  }

  return producePage(offset / kPageSize);
}

uint64_t Pageset::getSize() const { return size_; }

size_t Pageset::roundSize(size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size)) {
    throw InvalidParameterException();
  }

  return rounded;
}

AnonymousPageset::AnonymousPageset(size_t size, std::vector<physaddr_t> pages)
    : Pageset(size), pages_(std::move(pages)) {}

// Nothing is locked here. This runs when the last reference is gone, and a mapping holds one for as
// long as it exists, so there is neither a fault to race with nor a page table still translating
// through any of these.
AnonymousPageset::~AnonymousPageset() {
  for (auto page : pages_) {
    if (materialized(page)) {
      freePage(page);
    }
  }
}

void AnonymousPageset::claim(size_t index, size_t count) {
  Lock::Region lock(pagesLock_);

  for (auto slot = index; slot < index + count; ++slot) {
    if (pages_[slot] == kUnallocated) {
      pages_[slot] = kAllocated;
    }
  }
}

PagesetRef AnonymousPageset::create(size_t size) {
  auto rounded = roundSize(size);
  if (rounded > kMaxSize) {
    throw InvalidParameterException();
  }

  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<physaddr_t> pages(rounded / kPageSize, kUnallocated);

  return (new AnonymousPageset(rounded, std::move(pages)))->makeShared<Pageset>();
}

physaddr_t AnonymousPageset::producePage(size_t index) {
  Lock::Region lock(pagesLock_);
  auto &slot = pages_[index];

  if (slot == kUnallocated) {
    return 0;
  }

  // Zeroed, because this page has never been anywhere and the process about to see it has no claim
  // on whatever was in it. Under the lock, so that two processors faulting on the same offset agree
  // on which page it is rather than each producing one and one of them leaking.
  if (slot == kAllocated) {
    slot = allocatePage(true);
  }

  return slot;
}

PhysicalPageset::PhysicalPageset(physaddr_t address, size_t size)
    : Pageset(size), address_(address) {}

// Every page of one of these is there already, so a claim has nothing to say about it.
void PhysicalPageset::claim(size_t, size_t) {}

PagesetRef PhysicalPageset::create(physaddr_t address, size_t size) {
  if (address % kPageSize) {
    throw InvalidParameterException();
  }

  auto rounded = roundSize(size);

  // A range that runs off the end of the address space is not a range. Written as a subtraction so
  // that the check itself cannot wrap.
  if (rounded > std::numeric_limits<physaddr_t>::max() - address) {
    throw OutOfBoundsException();
  }

  return (new PhysicalPageset(address, rounded))->makeShared<Pageset>();
}

physaddr_t PhysicalPageset::producePage(size_t index) { return address_ + index * kPageSize; }
} // namespace desktop::kernel
