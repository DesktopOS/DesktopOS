/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

#include <cstring>
#include <internal/vmar.h>

namespace desktop::kernel {

// What a set of permissions allows, asked rather than compared: the permissions are combinations
// rather than bits, so every one of these is a list of the combinations that contain the right.
static bool writable(MemoryPermissions permissions) {
  return (permissions == MemoryPermissions::kReadWrite) ||
         (permissions == MemoryPermissions::kReadWriteExecute);
}

static bool executable(MemoryPermissions permissions) {
  return (permissions == MemoryPermissions::kReadExecute) ||
         (permissions == MemoryPermissions::kReadWriteExecute);
}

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
  Mapping mapping{Kind::kAnonymous, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, nullptr,
                  0};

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

  // A read-only pageset mapping in the way becomes a copy of itself, which leaves a hole here for
  // the record below to claim. Everything that can refuse the range has refused it by the time this
  // returns, and everything after it is the region changing.
  auto copies = privatise(requestedStart, rounded, mapping);

  if (!mappings_.allocateAt(requestedStart, rounded, mapping)) {
    // Not reachable: privatise leaves the range holding nothing but holes and records equal to this
    // one. The pages go back by hand, since nothing owns them until they are placed.
    for (const auto &copy : copies) {
      freePage(copy.page);
    }

    throw AlreadyExistsException();
  }

  place(copies);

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
  if (write && !writable(permissions)) {
    return false;
  }

  if (fetch && !executable(permissions)) {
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

  auto pageset = mapping->payload.kind == Kind::kPageset;
  physaddr_t physical;

  if (pageset) {
    // The pageset decides whether there is a page at all. A page it has not allocated is one this
    // mapping shows the place of and nothing more, so the access fails the way an access to an
    // address nothing covers does.
    physical = mapping->payload.pageset->fault(mapping->payload.base + page);
    if (!physical) {
      return false;
    }
  } else {
    // The page before the tables that will hold it, so that a table allocation running out of
    // memory does not strand it. Tables that were built are left in place: they cost one page each,
    // the next fault in the same two megabytes reuses them, and destroyUserAddressSpace releases
    // them anyway.
    physical = allocatePage(true);
  }

  try {
    mapUserPage(space_->root(), address, physical, permissions, mapping->payload.cache);
  } catch (...) {
    // Only a page this produced. One that came from a pageset is the pageset's, which has already
    // recorded it and will hand it to the next mapping that asks.
    if (!pageset) {
      freePage(physical);
    }

    throw;
  }

  // No shootdown. Neither a missing leaf nor a missing table above it is cached, so no processor
  // holds a translation for this address that the new entry contradicts.
  return true;
}

uintptr_t Vmar::limit() const { return limit_; }

uintptr_t Vmar::map(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                    MemoryCache cache, PagesetRef pageset, size_t pagesetOffset) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (pagesetOffset % kPageSize)) {
    throw InvalidParameterException();
  }

  // A window onto a pageset has to be a window onto pages the pageset has, whether or not they are
  // allocated yet. Arranged so that neither comparison can wrap.
  auto extent = pageset->getSize();
  if ((pagesetOffset >= extent) || (rounded > extent - pagesetOffset)) {
    throw OutOfBoundsException();
  }

  if (!requestedStart) {
    // The address first and the record second, because the record says where the pageset is
    // relative to address zero and there is no such number until the address is known.
    auto address = mappings_.findFree(rounded, kPageSize);
    if (!address) {
      return 0;
    }

    mappings_.allocateAt(
        address, rounded,
        Mapping{Kind::kPageset, permissions, cache, std::move(pageset), pagesetOffset - address});

    return address;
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

  // Mapping the same part of the same pageset the same way over addresses that already show it is
  // not a conflict: the payloads are equal, so allocateAt leaves what is there alone.
  if (!mappings_.allocateAt(requestedStart, rounded,
                            Mapping{Kind::kPageset, permissions, cache, std::move(pageset),
                                    pagesetOffset - requestedStart})) {
    throw AlreadyExistsException();
  }

  return requestedStart;
}

void Vmar::place(const std::vector<PageCopy> &copies) {
  for (size_t i = 0; i < copies.size(); ++i) {
    try {
      mapUserPage(space_->root(), reinterpret_cast<void *>(copies[i].address), copies[i].page,
                  MemoryPermissions::kReadWrite, MemoryCache::kWriteBack);
    } catch (...) {
      // Only the pages still in hand. A page that was placed belongs to the record covering its
      // address, which gives it back with the rest of the region.
      for (auto j = i; j < copies.size(); ++j) {
        freePage(copies[j].page);
      }

      throw;
    }
  }

  // No shootdown. privatise took the entries down and shot them down, so what is being written over
  // is an absence, which no processor holds a translation for.
}

std::vector<Vmar::PageCopy> Vmar::privatise(uintptr_t start, size_t size,
                                            const Mapping &anonymous) {
  auto limit = start + size;

  // What is to be copied, worked out before any of it is. A span's record is gone by the time its
  // pages are placed, so the reference kept here is what holds the pageset up in between -- and a
  // range that has to be refused has to be refused with the region as it was found.
  struct Source {
    uintptr_t start;
    uintptr_t limit;
    PagesetRef pageset;
    uintptr_t base;
  };

  std::vector<Source> sources;
  size_t pages = 0;

  for (const auto &span : mappings_) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from >= to) {
      continue;
    }

    if (span.payload.kind == Kind::kAnonymous) {
      // Memory that is already here and already local, which allocateAt would leave alone. Asked
      // here as well so that a range it would refuse is refused before any pageset in the same
      // range has been taken apart.
      if (!(span.payload == anonymous)) {
        throw AlreadyExistsException();
      }

      continue;
    }

    // A mapping that can be written through shows memory something else may be writing to, and a
    // private copy of it would quietly stop showing those writes. Only a read-only mapping is a
    // view of something that cannot change underneath the copy.
    if (writable(span.payload.permissions)) {
      throw InvalidOperationException();
    }

    sources.push_back(Source{from, to, span.payload.pageset, span.payload.base});
    pages += (to - from) / kPageSize;
  }

  // Reserved up front so that the fill below can only fail on a page of its own, which is the one
  // thing it knows how to give back.
  std::vector<PageCopy> copies;
  copies.reserve(pages);

  try {
    for (const auto &source : sources) {
      for (auto address = source.start; address < source.limit; address += kPageSize) {
        // Zero where the pageset never claimed the page. The mapping shows the place of a page that
        // does not exist, which is the same nothing as an address nothing backs yet, so what the
        // caller gets is what it would have got there: a new page of zeroes.
        //
        // The pages are read through the direct map, which covers real memory. A pageset made out
        // of physical addresses that are not memory cannot be copied this way, and only the initial
        // process can make one.
        auto page = source.pageset->fault(source.base + address);
        auto copy = allocatePage(!page);
        if (page) {
          memcpy(physicalAddressToVirtual(copy), physicalAddressToVirtual(page), kPageSize);
        }

        copies.push_back(PageCopy{address, copy});
      }
    }
  } catch (...) {
    for (const auto &copy : copies) {
      freePage(copy.page);
    }

    throw;
  }

  // The point of no return, which everything that could fail is now behind. The entries go without
  // the pages behind them -- those are the pageset's -- and the records go with them, leaving a
  // hole with nothing mapped in it, which is a state the region can be left in on its own.
  for (const auto &source : sources) {
    unmapUserPages(space_->root(), reinterpret_cast<void *>(source.start),
                   source.limit - source.start);
    mappings_.release(source.start, source.limit - source.start);
  }

  return copies;
}

void Vmar::release(uintptr_t start, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  // A span at a time, clipped to the range, because what happens to the pages depends on what the
  // span is and a range can run across several spans. The records are still there while this runs,
  // which is what makes the payload available to ask.
  auto limit = start + rounded;
  for (const auto &span : mappings_) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from < to) {
      unmap(span.payload, from, to - from);
    }
  }

  mappings_.release(start, rounded);
}

void Vmar::releaseAll() {
  // The records rather than the whole reservation. A reservation is as large as its owner asked
  // for and is mostly empty, so walking it page by page would cost a walk per page of address
  // space rather than per page of memory.
  for (const auto &span : mappings_) {
    unmap(span.payload, span.start, span.limit - span.start);
  }

  mappings_.reset(start_, limit_);
}

AddressSpace &Vmar::space() const { return *space_; }

void Vmar::unmap(const Mapping &mapping, uintptr_t start, size_t size) {
  auto address = reinterpret_cast<void *>(start);

  // A pageset's pages are not this address space's to give back. They are the pageset's, it may
  // have them mapped elsewhere as well, and it frees them itself once nothing names it any more --
  // which the reference in the record is part of deciding.
  if (mapping.kind == Kind::kPageset) {
    unmapUserPages(space_->root(), address, size);
  } else {
    freeUserPages(space_->root(), address, size);
  }
}

uintptr_t Vmar::start() const { return start_; }
} // namespace desktop::kernel
