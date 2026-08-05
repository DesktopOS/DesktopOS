/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

#include <internal/pageset.h>
#include <utility>

namespace desktop::kernel {

Pageset::Pageset(Kind kind, size_t size, std::vector<physaddr_t> pages)
    : pages_(std::move(pages)), size_(size), kind_(kind) {
  initializationComplete();
}

void Pageset::allocate(size_t offset, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (offset % kPageSize)) {
    throw InvalidParameterException();
  }

  // Arranged so that neither comparison can wrap, which a request larger than the whole pageset
  // would otherwise do.
  if ((offset >= size_) || (rounded > size_ - offset)) {
    throw OutOfBoundsException();
  }

  // The whole range was found to be inside the pageset before anything below is written, and
  // claiming a page cannot fail, so there is no half-done state for a caller to be left in.
  Lock::Region lock(pagesLock_);

  for (auto slot = offset / kPageSize; slot < (offset + rounded) / kPageSize; ++slot) {
    if (pages_[slot] == kUnallocated) {
      pages_[slot] = kAllocated;
    }
  }
}

// Nothing is locked here. This runs when the last reference is gone, and a mapping holds one for as
// long as it exists, so there is neither a fault to race with nor a page table still translating
// through any of these.
Pageset::~Pageset() {
  if (kind_ != Kind::kAnonymous) {
    return;
  }

  for (auto page : pages_) {
    if (materialized(page)) {
      freePage(page);
    }
  }
}

PagesetRef Pageset::create(size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (rounded > kMaxSize)) {
    throw InvalidParameterException();
  }

  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<physaddr_t> pages(rounded / kPageSize, kUnallocated);

  return (new Pageset(Kind::kAnonymous, rounded, std::move(pages)))->makeShared<Pageset>();
}

uint64_t Pageset::getSize() const { return size_; }
} // namespace desktop::kernel
