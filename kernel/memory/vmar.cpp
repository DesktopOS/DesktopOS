/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

#include <internal/vmar.h>

namespace desktop::kernel {

Vmar::Vmar(AddressSpaceRef space) : space_(std::move(space)), start_(0), limit_(0) {
  initializationComplete();
}

Vmar::~Vmar() {
  // A reservation that was built but never placed owns nothing and, never having been published,
  // cannot be found by anything that would want the lock unreserve takes. Reaching for that lock
  // here would deadlock the caller that is still holding it.
  if (!limit_) {
    return;
  }

  space_->unreserve(*this);
}

uintptr_t Vmar::allocate(uintptr_t requestedStart, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size)) {
    throw InvalidParameterException();
  }

  // Anonymous memory is read/write and says so in the record rather than in the entry, because the
  // entry does not exist until the page is touched.
  Mapping mapping{Kind::kAnonymous, MemoryPermissions::kReadWrite};

  if (!requestedStart) {
    return mappings_.allocate(rounded, kPageSize, mapping);
  }

  if (requestedStart % kPageSize) {
    throw InvalidParameterException();
  }

  // Asked before allocateAt, which refuses both this and an overlap, so that a caller can tell a
  // region outside the reservation from one that is inside it and taken.
  if ((requestedStart < start_) || (requestedStart >= limit_) ||
      (rounded > limit_ - requestedStart)) {
    throw OutOfBoundsException();
  }

  if (!mappings_.allocateAt(requestedStart, rounded, mapping)) {
    throw AlreadyExistsException();
  }

  return requestedStart;
}

void Vmar::attach(uintptr_t start, uintptr_t limit) {
  start_ = start;
  limit_ = limit;
  mappings_.reset(start, limit);
}

VmarRef Vmar::create(AddressSpaceRef space) {
  return (new Vmar(std::move(space)))->makeShared<Vmar>();
}

bool Vmar::fault(uintptr_t page, bool write, bool fetch) {
  auto mapping = mappings_.find(page);
  if (!mapping) {
    return false;
  }

  auto permissions = mapping->payload.permissions;
  if (write && (permissions != MemoryPermissions::kReadWrite) &&
      (permissions != MemoryPermissions::kReadWriteExecute)) {
    return false;
  }

  if (fetch && (permissions != MemoryPermissions::kReadExecute) &&
      (permissions != MemoryPermissions::kReadWriteExecute)) {
    return false;
  }

  auto address = reinterpret_cast<void *>(page);
  auto pte = findUserPte(space_->root(), address);

  // Another processor faulted on the same page and reached this first. Its entry is as good as the
  // one this would have made, and mapUserPage refuses to write over a mapping that is already
  // there.
  if (pte && pte->present()) {
    return true;
  }

  // The page before the tables that will hold it, so that a table allocation running out of memory
  // does not strand it. Tables that were built are left in place: they cost one page each, the next
  // fault in the same two megabytes reuses them, and destroyUserAddressSpace releases them anyway.
  auto physical = allocatePage(true);

  try {
    mapUserPage(space_->root(), address, physical, permissions);
  } catch (...) {
    freePage(physical);
    throw;
  }

  // No shootdown. Neither a missing leaf nor a missing table above it is cached, so no processor
  // holds a translation for this address that the new entry contradicts.
  return true;
}

uintptr_t Vmar::limit() const { return limit_; }

void Vmar::release(uintptr_t start, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  freeUserPages(space_->root(), reinterpret_cast<void *>(start), rounded);
  mappings_.release(start, rounded);
}

void Vmar::releaseAll() {
  // The records rather than the whole reservation. A reservation is as large as its owner asked
  // for and is mostly empty, so walking it page by page would cost a walk per page of address
  // space rather than per page of memory.
  for (const auto &span : mappings_) {
    freeUserPages(space_->root(), reinterpret_cast<void *>(span.start), span.limit - span.start);
  }

  mappings_.reset(start_, limit_);
}

AddressSpace &Vmar::space() const { return *space_; }

uintptr_t Vmar::start() const { return start_; }
} // namespace desktop::kernel
