/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <cstring>
#include <kernel/vmar.h>
#include <vector>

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

// The same combination with the write taken out of it, which is what a page of the file cache is
// shown as until its first write has been asked about.
static MemoryPermissions readOnly(MemoryPermissions permissions) {
  switch (permissions) {
  case MemoryPermissions::kReadWrite:
    return MemoryPermissions::kRead;
  case MemoryPermissions::kReadWriteExecute:
    return MemoryPermissions::kReadExecute;
  default:
    return permissions;
  }
}

// MemoryPermissions lists combinations rather than exposing its bits. This spelling is used only
// to compare a requested protection with the immutable ceiling a mapping began with.
static unsigned permissionBits(MemoryPermissions permissions) {
  switch (permissions) {
  case MemoryPermissions::kNoAccess:
    return 0;
  case MemoryPermissions::kRead:
    return 1;
  case MemoryPermissions::kReadWrite:
    return 1 | 2;
  case MemoryPermissions::kReadExecute:
    return 1 | 4;
  case MemoryPermissions::kReadWriteExecute:
    return 1 | 2 | 4;
  }

  throw InvalidParameterException();
}

Vmar::Vmar(AddressSpaceRef space) : space_(std::move(space)), start_(0), limit_(0) {}

Vmar::~Vmar() {
  // Off every pageset's reverse map first, and before the spans go. What a pageset must never do is
  // walk an entry whose reservation has gone, and this is the only place one can go.
  for (const auto &entry : mapped_) {
    entry->pageset->detachMapping(*entry);
  }

  mapped_.clear();

  // A reservation that was built but never placed owns nothing and, never having been published,
  // cannot be found by anything that would want the lock unreserve takes. Reaching for that lock
  // here would deadlock the caller that is still holding it.
  if (!limit_) {
    return;
  }

  space_->unreserve(*this);
}

uintptr_t Vmar::allocate(uintptr_t requestedStart, size_t size, MemoryPermissions permissions) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size)) {
    throw InvalidParameterException();
  }

  // Anonymous memory says how it may be reached in the record rather than in an entry, because an
  // entry does not exist until the page is touched.
  Mapping mapping{Kind::kAnonymous, permissions, permissions, MemoryCache::kWriteBack, nullptr, 0};

  if (!requestedStart) {
    return mappings_.allocate(rounded, kPageSize, mapping);
  }

  if (requestedStart % kPageSize) {
    throw InvalidParameterException();
  }

  // Asked before privatise, which refuses an overlap it cannot take over, so that a caller can tell
  // a region outside the reservation from one that is inside it and taken.
  if ((requestedStart < start_) || (requestedStart >= limit_) ||
      (rounded > limit_ - requestedStart)) {
    throw OutOfBoundsException();
  }

  // The records over the whole range, with a read-only pageset mapping in the way becoming a
  // copy-on-write mapping of the same pages rather than a copy of them. Nothing is allocated and no
  // page is touched: what makes a page eligible for a copy is the record, and what takes the copy
  // is the first write to it.
  privatise(requestedStart, rounded, mapping);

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

Vmar::FaultAnswer Vmar::fault(uintptr_t page, bool write, bool fetch, bool allowPager) {
  auto mapping = mappings_.find(page);
  if (!mapping) {
    return {FaultAnswer::Kind::kRejected};
  }

  const auto &record = mapping->payload;
  if (record.permissions == MemoryPermissions::kNoAccess) {
    return {FaultAnswer::Kind::kRejected};
  }

  if (write && !writable(record.permissions)) {
    return {FaultAnswer::Kind::kRejected};
  }

  if (fetch && !executable(record.permissions)) {
    return {FaultAnswer::Kind::kRejected};
  }

  auto address = reinterpret_cast<void *>(page);
  auto pte = findUserPte(space_->root(), address);
  auto present = pte && pte->present();

  // An entry that already allows the access: another processor faulted on the same page and reached
  // this first, and what it left is as good as what this would make. A read-only entry under a
  // write is not that. It is either a copy-on-write page reaching the write it has been waiting
  // for, or a page of the file cache whose first write has yet to be asked about; a mapping that
  // forbids writing refused this above and anonymous memory is never mapped read-only.
  if (present && (!write || pte->writable())) {
    return {FaultAnswer::Kind::kResolved};
  }

  // What the pageset has at this offset, which is what a pageset mapping shows and what a
  // copy-on-write mapping copies. Anonymous memory has no pageset to ask.
  physaddr_t shared = 0;

  // Whether the pageset says this page may be written through. A copy-on-write span asks the
  // pageset nothing about writing -- what it does with a write is take a copy -- so only a window
  // onto a pageset passes the write down.
  auto writeThrough = write && (record.kind == Kind::kPageset);
  auto mayWrite = true;

  if (record.kind != Kind::kAnonymous) {
    auto backing = record.pageset->fault(record.base + page, writeThrough, allowPager);

    if (backing.kind == PagesetFault::Kind::kWait) {
      return {FaultAnswer::Kind::kWait, std::move(backing.request), SystemCallError::kNotReady};
    }
    if (backing.kind == PagesetFault::Kind::kFailed) {
      return {FaultAnswer::Kind::kRejected, nullptr, backing.error};
    }
    if (backing.kind == PagesetFault::Kind::kReady) {
      shared = backing.physical;
      mayWrite = backing.writable;
    }

    // The pageset decides whether there is a page at all. One it has not allocated is a page a
    // pageset mapping shows the place of and nothing more, so the access fails the way an access to
    // an address nothing covers does.
    if ((backing.kind == PagesetFault::Kind::kAbsent) && (record.kind == Kind::kPageset)) {
      return {FaultAnswer::Kind::kRejected};
    }
  }

  physaddr_t physical;
  auto permissions = record.permissions;
  auto owned = true;

  if (!shared) {
    // Anonymous memory, or a copy-on-write page the pageset never claimed. The two are the same
    // nothing: there is nothing to copy, so what the address gets is what an address nothing backed
    // would have given it, a new page of zeroes.
    //
    // The page before the tables that will hold it, so that a table allocation running out of
    // memory does not strand it. Tables that were built are left in place: they cost one page each,
    // the next fault in the same two megabytes reuses them, and destroyUserAddressSpace releases
    // them anyway.
    physical = allocatePage(true);
  } else if (record.kind == Kind::kPageset) {
    // Read-only however the window was set up, until the pageset says this page has been written
    // to. That entry is the whole mechanism: it is what brings the first write back here to be
    // asked about, and the pager's answer to that question is where a format finds somewhere to put
    // the bytes -- before the write happens rather than after. See services/files.md.
    physical = shared;
    owned = false;

    if (!mayWrite) {
      permissions = readOnly(permissions);
    }
  } else if (write) {
    // The copy the mapping has been putting off, taken now that something is writing. It is taken
    // from the pageset as it stands rather than as it stood when vmarAlloc ran, which is what makes
    // this copy-on-write rather than a snapshot.
    //
    // The pages are reached through the direct map, which covers real memory. A pageset made out of
    // physical addresses that are not memory cannot be copied this way, and alloc refuses to build
    // a copy-on-write span over one -- so both addresses here name RAM.
    physical = allocatePage(false);
    memcpy(physicalAddressToVirtual(physical), physicalAddressToVirtual(shared), kPageSize);
  } else {
    // Read-only however the record reads, because the entry that refuses the write is the whole
    // mechanism: it is what brings the write back here to be copied, and afterwards its write bit
    // is what says the page behind this address is a copy and not the pageset's.
    physical = shared;
    permissions = MemoryPermissions::kRead;
    owned = false;
  }

  try {
    if (present && !owned) {
      // The same page it was already showing, with the write it has just been granted. Not
      // remapCopiedUserPage, which would mark the page as this address space's own -- it is the
      // pageset's, and every other mapping of it is looking at the same memory.
      protectUserPages(space_->root(), address, kPageSize, permissions, record.cache, false);
    } else if (present) {
      // The copy replaces a page that was already there, so how many pages this address space has
      // does not change -- one went out as the other came in. What changes is that this one is its
      // own, where the page it replaced belonged to the pageset.
      remapCopiedUserPage(space_->root(), address, physical, permissions, record.cache);
      space_->adoptPage();
    } else {
      // No shootdown. Neither a missing leaf nor a missing table above it is cached, so no
      // processor holds a translation for this address that the new entry contradicts. Replacing
      // one is the other story, and remapCopiedUserPage tells it.
      space_->addPages(mapUserPage(space_->root(), address, physical, permissions, record.cache),
                       owned);
    }
  } catch (...) {
    // Only a page this produced. One that came from a pageset is the pageset's, which has already
    // recorded it and will hand it to the next mapping that asks.
    if (owned) {
      freePage(physical);
    }

    throw;
  }

  // A window onto a pageset shows whatever the pageset has, so the pages after this one can be
  // mapped now rather than at a trap each. A copy-on-write span is left alone: what it shows past
  // its first write is a mixture of its own pages and the pageset's, and bringing that forward
  // would mean deciding which without being asked.
  if (record.kind == Kind::kPageset) {
    mapAhead(record, page + kPageSize, mapping->limit);
  }

  return {FaultAnswer::Kind::kResolved};
}

void Vmar::mapAhead(const Mapping &record, uintptr_t from, uintptr_t limit) {
  auto end = from + kMapAhead * kPageSize;
  if (end > limit) {
    end = limit;
  }

  for (auto at = from; at < end; at += kPageSize) {
    auto address = reinterpret_cast<void *>(at);
    auto pte = findUserPte(space_->root(), address);
    if (pte && pte->present()) {
      continue;
    }

    auto backing = record.pageset->fault(record.base + at, false, false);
    if (backing.kind != PagesetFault::Kind::kReady) {
      return;
    }

    // Read-only for the same reason the fault above installs one, and worked out the same way: a
    // page brought forward must not arrive with a right the page that was asked for would not have.
    auto permissions = backing.writable ? record.permissions : readOnly(record.permissions);

    try {
      // Never this address space's own: mapAhead only ever shows pages a pageset already has.
      space_->addPages(
          mapUserPage(space_->root(), address, backing.physical, permissions, record.cache), false);
    } catch (...) {
      // Nothing was owed. This is work brought forward, and a table that could not be built is a
      // fault the program takes when it reaches that page, which is where it would have taken it.
      return;
    }
  }
}

uintptr_t Vmar::limit() const { return limit_; }

void Vmar::rememberMapping(const PagesetRef &pageset) {
  for (const auto &known : mapped_) {
    if (known->pageset == pageset) {
      return;
    }
  }

  auto entry = std::make_unique<PagesetMapping>();
  entry->vmar = this;
  entry->pageset = pageset;
  pageset->attachMapping(*entry);
  mapped_.push_back(std::move(entry));
}

void Vmar::revoke(const Pageset &pageset, size_t offset, physaddr_t frame) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;

    // A copy-on-write span shows the pageset's page until its first write, so it is one of these
    // too. What keeps this from taking down a page it has already copied is the frame: the entry
    // then names the copy and not what is being revoked.
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    // Where this span shows that offset, if it shows it at all. `base` is the offset address zero
    // would name, so the address is the offset less it -- and the subtraction wraps the same way
    // the addition in fault() does.
    auto address = offset - record.base;
    if ((address < span.start) || (address >= span.limit)) {
      continue;
    }

    // A pageset's page and never this address space's own, which is what revoke is for.
    if (unmapUserPageIf(space_->root(), reinterpret_cast<void *>(address), frame)) {
      space_->removePages({1, 0});
    }
  }
}

void Vmar::writeProtect(const Pageset &pageset, size_t offset, physaddr_t frame) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;

    // A copy-on-write span shows the pageset's page until its first write, and shows it read-only
    // already; a page it has copied names a different frame. Either way this finds nothing to do,
    // and the frame check below is what says so.
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    auto address = offset - record.base;
    if ((address < span.start) || (address >= span.limit)) {
      continue;
    }

    protectUserPageIf(space_->root(), reinterpret_cast<void *>(address), frame);
  }
}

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

    // Remembered before the span is installed, so that a pageset never has a window onto it that
    // its reverse map does not know about -- which is what a reclaim walking that map is relying
    // on.
    rememberMapping(pageset);
    mappings_.allocateAt(address, rounded,
                         Mapping{Kind::kPageset, permissions, permissions, cache,
                                 std::move(pageset), pagesetOffset - address});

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

  rememberMapping(pageset);

  // Mapping the same part of the same pageset the same way over addresses that already show it is
  // not a conflict: the payloads are equal, so allocateAt leaves what is there alone.
  if (!mappings_.allocateAt(requestedStart, rounded,
                            Mapping{Kind::kPageset, permissions, permissions, cache,
                                    std::move(pageset), pagesetOffset - requestedStart})) {
    throw AlreadyExistsException();
  }

  return requestedStart;
}

bool Vmar::protect(uintptr_t start, size_t size, MemoryPermissions permissions) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  auto requested = permissionBits(permissions);
  auto limit = start + rounded;
  auto cursor = start;
  std::vector<RangeAllocator<Mapping>::Span> replacements;

  // Coverage and every ceiling before building a new table. A hole says this is not an existing
  // mapping all the way through; a ceiling violation is refused before any earlier span changes.
  for (const auto &span : mappings_) {
    if (span.limit <= cursor) {
      continue;
    }
    if ((span.start > cursor) || (cursor == limit)) {
      break;
    }

    auto from = cursor;
    auto to = std::min(span.limit, limit);
    if (requested & ~permissionBits(span.payload.maximumPermissions)) {
      throw AccessViolationException();
    }

    auto replacement = span.payload;
    replacement.permissions = permissions;
    replacements.push_back({from, to, std::move(replacement)});
    cursor = to;
  }

  if (cursor != limit) {
    return false;
  }

  // The replacement table is constructed transactionally. Once this returns, every operation
  // below edits an existing leaf or invalidates translations and cannot fail.
  mappings_.replace(start, rounded, replacements);

  for (const auto &span : replacements) {
    protectUserPages(space_->root(), reinterpret_cast<void *>(span.start), span.limit - span.start,
                     permissions, span.payload.cache, span.payload.kind == Kind::kCopyOnWrite);
  }

  return true;
}

void Vmar::privatise(uintptr_t start, size_t size, const Mapping &anonymous) {
  auto limit = start + size;

  // The spans the range will carry that are not simply anonymous, in address order, worked out
  // before any record is written. Everything this call can refuse is refused while building it.
  std::vector<Local> locals;

  for (const auto &span : mappings_) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from >= to) {
      continue;
    }

    switch (span.payload.kind) {
    case Kind::kAnonymous:
    case Kind::kCopyOnWrite:
      // Memory that is already here and already local is skipped, including its current and
      // maximum permissions. vmarAlloc fills holes rather than changing existing local memory;
      // vmarProtect is the call that changes how an existing mapping may be reached. A copy still
      // to take is kept as it is so that its pageset and offset survive.
      locals.push_back(Local{from, to, span.payload});
      break;

    case Kind::kPageset:
      // A mapping created writable shows memory something else may be writing to, and a private
      // copy of it would quietly stop showing those writes. A temporary read-only protection does
      // not change that original contract, so the immutable ceiling is what decides.
      if (writable(span.payload.maximumPermissions)) {
        throw InvalidOperationException();
      }

      // And the copy is taken through the direct map, which reaches RAM and nothing else. A pageset
      // over memory that is not RAM has no page this could copy from, so such a mapping cannot be
      // made local at all -- which is what keeps the memcpy in fault() below reachable only where
      // both of its addresses mean something.
      if (!span.payload.pageset->directMapped()) {
        throw InvalidOperationException();
      }

      // The pageset and the offset come across, because they are where the pages still are. The
      // permissions and cache do not: what is being described now is local memory, which is
      // read/write and write-back however the window onto the pageset was set up.
      locals.push_back(
          Local{from, to,
                Mapping{Kind::kCopyOnWrite, anonymous.permissions, anonymous.maximumPermissions,
                        anonymous.cache, span.payload.pageset, span.payload.base}});
      break;
    }
  }

  // No entry is disturbed by any of this. A page with no entry faults in when it is touched, and
  // one with a read-only entry over a pageset page already looks exactly like a copy-on-write page
  // that has not been written to -- which is what it now is.
  std::vector<RangeAllocator<Mapping>::Span> replacements;
  replacements.reserve(2 * locals.size() + 1);

  auto cursor = start;
  for (const auto &local : locals) {
    if (local.start > cursor) {
      replacements.push_back({cursor, local.start, anonymous});
    }

    replacements.push_back({local.start, local.limit, local.mapping});
    cursor = local.limit;
  }

  if (cursor < limit) {
    replacements.push_back({cursor, limit, anonymous});
  }

  mappings_.replace(start, size, replacements);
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

  switch (mapping.kind) {
  case Kind::kAnonymous:
    space_->removePages(freeUserPages(space_->root(), address, size));
    break;

  case Kind::kPageset:
    // A pageset's pages are not this address space's to give back. They are the pageset's, it may
    // have them mapped elsewhere as well, and it frees them itself once nothing names it any more
    // -- which the reference in the record is part of deciding.
    space_->removePages(unmapUserPages(space_->root(), address, size));
    break;

  case Kind::kCopyOnWrite:
    // Both at once, and not decidable from here: a span like this holds the pages it has copied
    // and the pages it is still showing from the pageset, in whatever order they were written in.
    // The entry is what knows, so the entry is what is asked.
    space_->removePages(freeCopiedUserPages(space_->root(), address, size));
    break;
  }
}

uintptr_t Vmar::start() const { return start_; }
} // namespace desktop::kernel
