/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtual memory address range object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <cstring>
#include <kernel/compress.h>
#include <kernel/guest_blocks.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <vector>

namespace desktop::kernel {

// Permission checks. MemoryPermissions values are combinations, not bits, so each check lists the
// combinations that include the right.
static bool writable(MemoryPermissions permissions) {
  return (permissions == MemoryPermissions::kReadWrite) ||
         (permissions == MemoryPermissions::kReadWriteExecute);
}

static bool executable(MemoryPermissions permissions) {
  return (permissions == MemoryPermissions::kReadExecute) ||
         (permissions == MemoryPermissions::kReadWriteExecute);
}

// The same permissions without write. File cache pages are mapped this way until their first write
// is approved.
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

// MemoryPermissions is a list of combinations, not bits. This encoding is only used to compare a
// requested protection with a mapping's original ceiling.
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

Vmar::Vmar(AddressSpaceRef space) : space_(std::move(space)), start_(0), limit_(0) {
  mappings_.charge().account = space_->account();
}

Vmar::~Vmar() {
  // Remove this from every pageset's reverse map before the spans go, so a pageset never walks an
  // entry whose reservation is gone. Each entry detaches itself as it is destroyed.
  mapped_.clear();

  // A reservation that was never placed owns nothing and was never published, so nothing else can
  // reach it. unreserve takes a lock the caller may still hold, so skip it.
  if (!limit_) {
    return;
  }

  space_->unreserve(*this);
}

// Whether `ceiling` allows everything `permissions` does.
static bool within(MemoryPermissions permissions, MemoryPermissions ceiling) {
  return !(permissionBits(permissions) & ~permissionBits(ceiling));
}

uintptr_t Vmar::allocate(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                         MemoryPermissions maximumPermissions, size_t alignment, uint32_t options,
                         UnmappedPagesets &unmapped) {
  auto rounded = alignUp(size, kPageSize);
  alignment = placementAlignment(alignment);
  if (!size || (rounded < size)) {
    throw InvalidParameterException();
  }

  // Anonymous memory records its permissions in the mapping record, since no entry exists until a
  // page is touched.
  //
  // The ceiling asked for limits reading and writing, but not execution: whether the memory may
  // become executable is decided by the kExecute of the handle vmarProtect is called through, which
  // is how a JIT writes code and then runs it. A kNoAccess ceiling stays so, which is how a guard
  // that can never be opened is made.
  auto ceiling = maximumPermissions;
  if (maximumPermissions == MemoryPermissions::kRead) {
    ceiling = MemoryPermissions::kReadExecute;
  } else if (maximumPermissions == MemoryPermissions::kReadWrite) {
    ceiling = MemoryPermissions::kReadWriteExecute;
  }

  if (!within(permissions, ceiling)) {
    throw InvalidParameterException();
  }

  Mapping mapping{Kind::kAnonymous, permissions, ceiling, MemoryCache::kWriteBack, nullptr, 0};

  if (!requestedStart) {
    return mappings_.allocate(rounded, kPageSize, alignment, mapping);
  }

  if (requestedStart % alignment) {
    throw InvalidParameterException();
  }

  // Checked before privatise, which rejects overlaps it cannot take over, so the caller can
  // distinguish a range outside the reservation from one that is inside but in use.
  if ((requestedStart < start_) || (requestedStart >= limit_) ||
      (rounded > limit_ - requestedStart)) {
    throw OutOfBoundsException();
  }

  if (options & kVmarReplace) {
    overwrite(requestedStart, rounded, mapping, unmapped);
    return requestedStart;
  }

  if (options & kVmarExclusive) {
    auto next = mappings_.following(requestedStart);
    if (next && (next->start < requestedStart + rounded)) {
      throw AlreadyExistsException();
    }
  }

  // Replace the records over the range. A read-only pageset mapping in the way becomes a
  // copy-on-write mapping of the same pages. Nothing is allocated or copied here; the first write
  // to a page takes the copy.
  privatise(requestedStart, rounded, mapping);

  return requestedStart;
}

void Vmar::overwrite(uintptr_t start, size_t size, const Mapping &anonymous,
                     UnmappedPagesets &unmapped) {
  auto limit = start + size;

  // What the range held, clipped to it, since how each part's pages are released depends on its
  // kind and the records are about to go. Copied before anything changes: this and the record
  // change are the only steps that can fail, and both fail with the region unchanged.
  std::vector<Spans::Span> previous;
  for (const auto &span : mappings_.within(start, limit)) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from < to) {
      previous.push_back({from, to, span.payload});
    }
  }

  mappings_.replace(start, size, {{start, limit, anonymous}});

  // As in release(). Each pageset keeps its reverse map entry until forgetUnmapped, so the
  // references copied above are never the last.
  auto showedPageset = false;
  for (const auto &span : previous) {
    unmap(span.payload, span.start, span.limit - span.start);
    if (span.payload.pageset) {
      markReleased(span.payload.pageset.get());
      showedPageset = true;
    }
  }

  space_->removePages(freeUserTables(space_->tables(), reinterpret_cast<void *>(start), size));

  if (showedPageset) {
    forgetUnmapped(unmapped);
  }
}

void Vmar::attach(uintptr_t start, uintptr_t limit) {
  start_ = start;
  limit_ = limit;
  mappings_.reset(start, limit);
}

VmarRef Vmar::create(AddressSpaceRef space) {
  return (new Vmar(std::move(space)))->makeShared<Vmar>();
}

Vmar::FaultAnswer Vmar::fault(uintptr_t page, bool write, bool fetch, bool allowPager,
                              bool blocks) {
  auto mapping = mappings_.find(page);
  if (!mapping) {
    return {FaultAnswer::Kind::kRejected};
  }

  const auto &record = mapping->payload;
  // Refused by the mapping rather than for want of one, which an exception handler is told: it is
  // the difference between SEGV_ACCERR and SEGV_MAPERR.
  if (record.permissions == MemoryPermissions::kNoAccess) {
    return {FaultAnswer::Kind::kRejected, nullptr, SystemCallError::kAccessDenied};
  }

  if (write && !writable(record.permissions)) {
    return {FaultAnswer::Kind::kRejected, nullptr, SystemCallError::kAccessDenied};
  }

  if (fetch && !executable(record.permissions)) {
    return {FaultAnswer::Kind::kRejected, nullptr, SystemCallError::kAccessDenied};
  }

  // Whoever touches a guest's memory first, the guest or its monitor, whose own mapping is in
  // single pages.
  if (blocks && (record.kind == Kind::kPageset) && record.pageset->wantsBlock(record.base + page)) {
    return {FaultAnswer::Kind::kBlock, nullptr, SystemCallError::kSuccess, record.pageset,
            record.base + page};
  }

  if (space_->isGuest() && mapBlock(*mapping, page)) {
    return {FaultAnswer::Kind::kResolved};
  }

  auto address = reinterpret_cast<void *>(page);
  auto pte = findUserPte(space_->root(), address);
  auto present = pte && pte->present();

  // A lazily freed page touched again. A write takes it back as it is, contents and all: until the
  // kernel takes the frame, the page holds what the program last wrote, and a program may count on
  // that, as an allocator reusing memory it freed does. A read or fetch shows it read-only and
  // still lazily freed, so reading memory it freed does not take the page back. See "Lazily freed
  // memory" in memory.md.
  if (pte && (present || pte->protectedPage()) && pte->lazy()) {
    if (write) {
      if (takeBackLazyUserPage(space_->tables(), address, record.permissions, record.cache)) {
        space_->tookBackLazyPage();
      }
    } else {
      showLazyUserPage(space_->tables(), address, record.permissions, record.cache);
    }
    return {FaultAnswer::Kind::kResolved};
  }

  // The entry already allows the access, because another processor handled the same fault first, or
  // took back a lazily freed page a read had shown without invalidating this processor's read-only
  // translation of it, which this one may still hold. A read-only entry under a write does not
  // count: it is a copy-on-write page or a file cache page whose first write needs approval.
  // (Mappings that forbid writing were rejected above, and anonymous memory is mapped read-only
  // only while lazily freed, which is handled above.)
  if (present && (!write || pte->writable())) {
    dropStaleTranslation(address);
    return {FaultAnswer::Kind::kResolved};
  }

  // A page of this address space that a sweep compressed.
  //
  // Handled before asking the pageset, regardless of record.kind, because the entry is more
  // specific: a compressed page in a copy-on-write span is already the copy, and the pageset must
  // not be asked.
  if (pte && pte->compressed()) {
    // A separate span so `--tree fault` shows the cost of faults that expand a page.
    KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "decompress");

    auto handle = pte->compressedHandle();
    auto copied = pte->copied();

    // Allocate first; if this throws, the entry and block are unchanged and AddressSpace::fault
    // sweeps and retries. No need to zero, since expansion writes every byte.
    auto physical = allocatePage(false);
    expandCompressedPage(handle, physicalAddressToVirtual(physical));

    // Use the mapping's full permissions. The read-only stage exists to route a first write to the
    // pager, and this page belongs to the address space. The copied bit is restored because
    // freeCopiedUserPages uses it to decide whether to free the frame.
    decompressUserPage(space_->tables(), address, physical, record.permissions, record.cache,
                       copied);
    space_->decompressPage(compressedBlockBytes(handle));

    // Released last, so nothing before it can fail after the block is gone.
    releaseCompressedPage(handle);
    return {FaultAnswer::Kind::kResolved};
  }

  // The pageset's page at this offset, which a pageset mapping shows and a copy-on-write mapping
  // copies. Anonymous memory has no pageset.
  physaddr_t shared = 0;

  // Whether the pageset allows writing this page. A copy-on-write span handles writes by copying,
  // so only a pageset mapping passes the write to the pageset.
  auto writeThrough = write && (record.kind == Kind::kPageset);
  auto mayWrite = true;

  if (record.kind != Kind::kAnonymous) {
    // Code and constant data are read where calls lead, not in order, so an image mapping asks for
    // the window around the fault rather than the run after it.
    auto backing = record.pageset->fault(record.base + page, writeThrough, allowPager,
                                         record.image ? Pageset::kImageFaultWindow : 0);

    if (backing.kind == PagesetFault::Kind::kWait) {
      return {FaultAnswer::Kind::kWait, std::move(backing.request), SystemCallError::kNotReady,
              nullptr, record.base + page};
    }
    if (backing.kind == PagesetFault::Kind::kFailed) {
      return {FaultAnswer::Kind::kRejected, nullptr, backing.error};
    }
    if (backing.kind == PagesetFault::Kind::kReady) {
      shared = backing.physical;
      mayWrite = backing.writable;
    }

    // A page the pageset has not claimed has no content, so a pageset mapping rejects the access as
    // if nothing were mapped there.
    if ((backing.kind == PagesetFault::Kind::kAbsent) && (record.kind == Kind::kPageset)) {
      return {FaultAnswer::Kind::kRejected};
    }
  }

  physaddr_t physical;
  auto permissions = record.permissions;
  auto owned = true;

  if (!shared) {
    // Anonymous memory, or a copy-on-write page the pageset never claimed. Either way there is
    // nothing to copy, so the address gets a new zero page.
    //
    // Allocated before any tables, so a table allocation failure does not leak it. Tables already
    // built are left in place: they cost a page each, the next fault in the same 2 MB reuses them,
    // and a release covering them, or destroyUserAddressSpace, frees them.
    physical = allocatePage(true);
  } else if (record.kind == Kind::kPageset) {
    // Read-only until the pageset says the page may be written. The read-only entry routes the
    // first write back here, and the pager's answer is where a file system allocates space for the
    // data, before the write happens. See services/files.md.
    physical = shared;
    owned = false;

    if (!mayWrite) {
      permissions = readOnly(permissions);
    }
  } else if (write) {
    // Take the copy now that the page is being written. It copies the pageset's current contents,
    // not those at vmarAlloc time, so this is copy-on-write rather than a snapshot.
    //
    // Both pages are accessed through the direct map, which only covers RAM. Allocation refuses to
    // build a copy-on-write span over a pageset of non-memory physical addresses, so both addresses
    // are RAM.
    physical = allocatePage(false);
    memcpy(physicalAddressToVirtual(physical), physicalAddressToVirtual(shared), kPageSize);
  } else {
    // Without write regardless of the record: the entry that refuses writes routes the first write
    // back here to be copied, and afterwards the write bit shows that the page is a private copy.
    // Execution stays as the span has it, since a debugged process's code is a copy-on-write span.
    physical = shared;
    permissions = readOnly(permissions);
    owned = false;
  }

  // The pageset holds a different frame at this offset from the one the entry shows: the page was
  // dropped and produced again, and the sweep that dropped it has not yet unmapped the old frame
  // here. Enabling a write through the entry would send stores to a frame that unmap is about to
  // take away and free, so the entry is replaced with the pageset's page instead.
  if (present && !owned && (pte->physicalAddress() != physical)) {
    if (unmapUserPageIf(space_->tables(), address, pte->physicalAddress())) {
      space_->removePages({1, 0});
    }
    present = false;
  }

  try {
    if (present && !owned) {
      // Same page as before, now with write permission. Not remapCopiedUserPage, which would mark
      // the page as owned by this address space; it belongs to the pageset and other mappings share
      // it.
      protectUserPages(space_->tables(), address, kPageSize, permissions, record.cache, false);
    } else if (present) {
      // The copy replaces a present page, so the page count is unchanged; only ownership changes,
      // from the pageset to this address space.
      remapCopiedUserPage(space_->tables(), address, physical, permissions, record.cache);
      space_->adoptPage();
    } else {
      // No invalidation: neither a missing leaf nor a missing table is cached, so no processor
      // holds a translation for this address. (Replacing an entry does need it; see
      // remapCopiedUserPage.)
      space_->addPages(mapUserPage(space_->tables(), address, physical, permissions, record.cache),
                       owned);
    }
  } catch (...) {
    // Only free a page this fault produced. A pageset's page stays with the pageset.
    if (owned) {
      freePage(physical);
    }

    throw;
  }

  // A pageset mapping shows whatever the pageset has, so map the following pages now to save a
  // fault each. A copy-on-write span does too, read-only, where a page has no entry yet: past the
  // first write it mixes private and pageset pages, and a private one always has an entry.
  if (record.kind != Kind::kAnonymous) {
    mapAhead(record, page + kPageSize, mapping->limit,
             record.image ? Pageset::kImageFaultWindow : kMapAhead);
  }

  return {FaultAnswer::Kind::kResolved};
}

bool Vmar::mapBlock(const Spans::Span &span, uintptr_t page) {
  auto &tables = space_->tables();

  // Mapped already: another processor of the guest's touched it first. Its entry allows all the
  // span does, since a change to the span's permissions takes it away.
  if (findGuestBlock(tables, page)) {
    return true;
  }

  const auto &record = span.payload;
  auto start = page - page % kMediumPageSize;
  if ((record.kind != Kind::kPageset) || (start < span.start) ||
      (span.limit - start < kMediumPageSize) || ((record.base + start) % kMediumPageSize) ||
      !guestBlocksSupported(record.cache)) {
    return false;
  }

  auto physical = record.pageset->block(record.base + start);
  if (!physical) {
    return false;
  }

  space_->removePages(unmapBlockPages(tables, start));
  space_->addPages(mapGuestBlock(tables, start, physical, record.permissions, record.cache), false);
  return true;
}

bool Vmar::isExecutable(uintptr_t page) {
  auto mapping = mappings_.find(page);
  return mapping && executable(mapping->payload.permissions);
}

bool Vmar::makePrivate(uintptr_t page) {
  auto mapping = mappings_.find(page);
  if (!mapping) {
    return false;
  }

  const auto &record = mapping->payload;
  if (record.permissions == MemoryPermissions::kNoAccess) {
    return false;
  }

  auto address = reinterpret_cast<void *>(page);
  auto pte = findUserPte(space_->root(), address);
  if (!pte || !pte->present()) {
    return false;
  }

  switch (record.kind) {
  case Kind::kAnonymous:
    // Taken back first, or the debugger's write could be lost when the kernel takes the frame.
    if (pte->lazy() &&
        takeBackLazyUserPage(space_->tables(), address, record.permissions, record.cache)) {
      space_->tookBackLazyPage();
    }
    return true;

  case Kind::kPageset:
    // The page belongs to the pageset and every mapping of it sees a write.
    return writable(record.permissions) && pte->writable();

  case Kind::kCopyOnWrite:
    break;
  }

  // Already this reservation's: a copy a write made, or one an earlier call made.
  if (pte->copied() || pte->writable()) {
    return true;
  }

  // As a write fault copies, but mapped with the span's own permissions, so code stays executable
  // and read-only.
  auto shared = pte->physicalAddress();
  auto physical = allocatePage(false);
  memcpy(physicalAddressToVirtual(physical), physicalAddressToVirtual(shared), kPageSize);

  try {
    remapCopiedUserPage(space_->tables(), address, physical, record.permissions, record.cache);
  } catch (...) {
    freePage(physical);
    throw;
  }

  space_->adoptPage();
  return true;
}

size_t Vmar::compressRun(size_t wanted, uintptr_t &cursor, size_t &looked, bool retry, Take take,
                         size_t &left) {
  auto most = (take == Take::kNone) ? kCompressRun : std::min(wanted, kCompressRun);
  auto examining = std::min(looked, kCompressRunLook);
  if (!most || !examining) {
    return 0;
  }

  for (const auto &span : mappings_.within(cursor, limit_)) {
    // Pages in a pageset mapping are not this reservation's to compress. Pageset::compressSome
    // handles them through the reverse map.
    if (span.payload.kind == Kind::kPageset) {
      cursor = span.limit;
      continue;
    }

    physaddr_t frames[kCompressRun];
    uintptr_t taken[kCompressRun];
    bool wasCopied[kCompressRun];
    size_t count = 0;

    // Unmap every entry in the run before reading any page. A write to a present, writable page
    // does not fault, so reading first could race a writer on another processor and store a torn
    // page. After the invalidation below, a write faults and blocks on the region lock the caller
    // holds.
    auto at = std::max(span.start, cursor);

    // The entry for `at`, or null where its table has yet to be found. Stepping along a table costs
    // far less than walking to each entry, and most of a pass only reads entries.
    Pte *entry = nullptr;
    while ((count < most) && (at < span.limit) && examining) {
      // Skip straight to the next address with an entry. Reservations are mostly empty, and
      // stepping a page at a time would spend the whole budget on untouched addresses.
      if (!entry || entry->invalid()) {
        at = nextUserPage(space_->root(), at, span.limit);
        if (at >= span.limit) {
          break;
        }
        entry = findUserPte(space_->root(), reinterpret_cast<void *>(at));
      }

      auto *pte = entry;
      auto address = reinterpret_cast<void *>(at);
      at += kPageSize;
      entry = (at % kMediumPageSize) ? pte + 1 : nullptr;
      --examining;
      --looked;

      // A lazily freed page is left for dropLazy, which frees it without storing anything.
      if (!pte->present() || pte->lazy()) {
        continue;
      }

      // A page that did not compress last time most likely still does not.
      if (pte->incompressible() && !retry) {
        continue;
      }

      // Only copied pages in a copy-on-write span belong to this address space; the rest are the
      // pageset's. The entry's copied bit (also read by freeCopiedUserPages) says which.
      auto copied = pte->copied();
      if ((span.payload.kind == Kind::kCopyOnWrite) && !copied) {
        continue;
      }

      if ((take != Take::kAny) && (pte->takeAccessed() || (take == Take::kNone))) {
        ++left;
        continue;
      }

      auto frame = pte->physicalAddress();
      if (!detachUserPage(space_->root(), address, frame)) {
        continue;
      }

      frames[count] = frame;
      taken[count] = at - kPageSize;
      wasCopied[count] = copied;
      ++count;
    }

    cursor = at;

    if (!count) {
      // Out of budget partway, or this span had nothing to take: the next span may.
      if (!examining) {
        return 0;
      }
      continue;
    }

    KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "compress");

    // One invalidation for the run, over the addresses actually taken. Since the walk skips whole
    // tables, the full stepped range could be enormous.
    invalidateUserTlbRange(space_->tables(), reinterpret_cast<void *>(taken[0]),
                           (taken[count - 1] - taken[0]) / kPageSize + 1);

    size_t freed = 0;
    for (size_t i = 0; i < count; ++i) {
      auto address = reinterpret_cast<void *>(taken[i]);
      bool incompressible = false;
      auto handle = compressPage(physicalAddressToVirtual(frames[i]), &incompressible);

      // The page did not compress well enough, or the store could not grow. Put it back
      // unchanged, but for the mark that it did not compress: compression must never lose a page
      // it could not store.
      if (!handle) {
        reattachUserPage(space_->tables(), address, frames[i], span.payload.permissions,
                         span.payload.cache, wasCopied[i], incompressible);
        continue;
      }

      compressUserPage(space_->root(), address, handle, wasCopied[i]);
      space_->compressPage(compressedBlockBytes(handle));

      // Freed after the entry changes and after the invalidation above, so no stale translation
      // can reach a frame that has been reallocated.
      freePage(frames[i]);
      ++freed;
    }

    return freed;
  }

  // Every span from the cursor on has been examined.
  cursor = limit_;
  return 0;
}

void Vmar::mapAhead(const Mapping &record, uintptr_t from, uintptr_t limit, size_t pages) {
  auto end = from + pages * kPageSize;
  if (end > limit) {
    end = limit;
  }

  // A guest's next 2 MB may be mapped as a block, which its own fault finds out.
  if (space_->isGuest()) {
    end = std::min<uintptr_t>(end, alignUp(from, kMediumPageSize));
  }

  auto copyOnWrite = record.kind == Kind::kCopyOnWrite;
  for (auto at = from; at < end; at += kPageSize) {
    auto address = reinterpret_cast<void *>(at);
    auto pte = findUserPte(space_->root(), address);
    if (pte && pte->present()) {
      continue;
    }

    // In a copy-on-write span, any entry at all may be this reservation's own page: a copy that was
    // compressed, or one kept behind kNoAccess. Only an empty entry still shows the pageset.
    if (copyOnWrite && pte && !pte->invalid()) {
      continue;
    }

    // Stops at a compressed page too: a fault in front of one is no reason to expand it.
    auto backing = record.pageset->faultAhead(record.base + at);
    if (backing.kind != PagesetFault::Kind::kReady) {
      return;
    }

    // Read-only on the same terms as in fault(): a page mapped ahead must not get a right the
    // faulting page would not have. An unwritten copy-on-write page is always read-only, so its
    // first write takes the copy.
    auto permissions =
        (backing.writable && !copyOnWrite) ? record.permissions : readOnly(record.permissions);

    try {
      // Never owned by this address space: mapAhead only maps pages the pageset already has.
      space_->addPages(
          mapUserPage(space_->tables(), address, backing.physical, permissions, record.cache),
          false);
    } catch (...) {
      // Mapping ahead is optional. If a table cannot be built, the program takes the fault when it
      // reaches the page.
      return;
    }
  }
}

uintptr_t Vmar::limit() const { return limit_; }

bool Vmar::rememberMapping(const PagesetRef &pageset, bool image, bool writable) {
  for (const auto &known : mapped_) {
    if (known->pageset == pageset) {
      return pageset->markMapping(*known, known->image || image, known->writable || writable);
    }
  }

  // Room first, so nothing can fail once the pageset has counted the entry. An entry the pageset
  // refuses was never attached, and is destroyed holding nothing.
  mapped_.reserve(mapped_.size() + 1);
  auto entry = std::make_unique<PagesetMapping>();
  entry->vmar = this;
  entry->pageset = pageset;
  if (!pageset->attachMapping(*entry, image, writable)) {
    return false;
  }
  mapped_.push_back(std::move(entry));
  return true;
}

bool Vmar::futexKey(uintptr_t address, FutexKey &key) const {
  auto mapping = mappings_.find(pageAlign(address));
  if (!mapping) {
    return false;
  }

  // Whatever the mapping allows: a waiter only reads the word, and the key names what backs it,
  // which a read-only mapping shares with a writable one of the same pageset.
  const auto &record = mapping->payload;

  // `base` is the pageset offset corresponding to address zero, so a word's offset is its address
  // plus base.
  if (record.kind == Kind::kPageset) {
    key = {reinterpret_cast<uintptr_t>(record.pageset.get()), record.base + address};
    return true;
  }

  key = {reinterpret_cast<uintptr_t>(space_.get()), address};
  return true;
}

void Vmar::revoke(const Pageset &pageset, size_t offset, physaddr_t frame) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;

    // A copy-on-write span shows the pageset's page until the first write, so it is included. Pages
    // it has already copied are safe because the entry then refers to the copy, not the revoked
    // frame.
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    // The address where this span shows that offset, if any. `base` is the offset of address zero,
    // so the address is offset minus base; the subtraction wraps the same way the addition in
    // fault() does.
    auto address = offset - record.base;
    if ((address < span.start) || (address >= span.limit)) {
      continue;
    }

    if (space_->isGuest()) {
      space_->removePages(dropGuestBlocksIf(space_->tables(), address, &frame, 1));
    }

    // Always a pageset page, never owned by this address space.
    if (unmapUserPageIf(space_->tables(), reinterpret_cast<void *>(address), frame)) {
      space_->removePages({1, 0});
    }
  }
}

void Vmar::revokeRun(const Pageset &pageset, size_t offset, const physaddr_t *frames,
                     size_t count) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    // Where this span shows the run, as revoke() finds one page, clipped to the span. A run that
    // would wrap around the address space is not one any span shows.
    auto first = offset - record.base;
    auto last = first + count * kPageSize;
    if (last < first) {
      continue;
    }

    auto start = std::max<uintptr_t>(first, span.start);
    auto end = std::min<uintptr_t>(last, span.limit);
    if (start >= end) {
      continue;
    }

    auto skip = (start - first) / kPageSize;
    auto pages = (end - start) / kPageSize;
    if (space_->isGuest()) {
      space_->removePages(dropGuestBlocksIf(space_->tables(), start, frames + skip, pages));
    }
    if (auto removed = unmapUserPagesIf(space_->tables(), reinterpret_cast<void *>(start),
                                        frames + skip, pages)) {
      space_->removePages({removed, 0});
    }
  }
}

uint64_t Vmar::takeAccesses(const Pageset &pageset, size_t offset, const physaddr_t *frames,
                            size_t count) {
  assert(!space_->isGuest() && (count <= 64));

  uint64_t used = 0;
  for (const auto &span : mappings_) {
    const auto &record = span.payload;
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    // Where this span shows the run, found and clipped as in revokeRun.
    auto first = offset - record.base;
    auto last = first + count * kPageSize;
    if (last < first) {
      continue;
    }

    auto end = std::min<uintptr_t>(last, span.limit);
    Pte *entry = nullptr;
    for (auto at = std::max<uintptr_t>(first, span.start); at < end; at += kPageSize) {
      if (!entry || !(at % kMediumPageSize)) {
        entry = findUserPte(space_->root(), reinterpret_cast<void *>(at));

        // No table, so nothing up to the next one either.
        if (!entry) {
          at = alignUp(at + 1, kMediumPageSize) - kPageSize;
          continue;
        }
      } else {
        ++entry;
      }

      // By frame, as revokeRun matches: a copy-on-write page already copied is not the pageset's.
      auto index = (at - first) / kPageSize;
      if (frames[index] && entry->present() && (entry->physicalAddress() == frames[index]) &&
          entry->takeAccessed()) {
        used |= uint64_t{1} << index;
      }
    }
  }

  return used;
}

void Vmar::revokeAll(const Pageset &pageset) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    unmap(record, span.start, span.limit - span.start);
  }
}

void Vmar::writeProtect(const Pageset &pageset, size_t offset, physaddr_t frame) {
  for (const auto &span : mappings_) {
    const auto &record = span.payload;

    // Copy-on-write spans already show the pageset's page read-only, and copied pages refer to a
    // different frame, so the frame check below finds nothing to do for them.
    if ((record.kind == Kind::kAnonymous) || (record.pageset.get() != &pageset)) {
      continue;
    }

    auto address = offset - record.base;
    if ((address < span.start) || (address >= span.limit)) {
      continue;
    }

    // Never in a guest's block: only a pager's pages are written back, and none of those are.
    protectUserPageIf(space_->tables(), reinterpret_cast<void *>(address), frame);
  }
}

uintptr_t Vmar::map(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                    MemoryPermissions maximumPermissions, MemoryCache cache, PagesetRef pageset,
                    size_t pagesetOffset, bool image) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (pagesetOffset % kPageSize) ||
      !within(permissions, maximumPermissions)) {
    throw InvalidParameterException();
  }

  // The mapped range must lie within the pageset, whether or not its pages are allocated yet.
  // Arranged so neither comparison can wrap.
  auto extent = pageset->getSize();
  if ((pagesetOffset >= extent) || (rounded > extent - pagesetOffset)) {
    throw OutOfBoundsException();
  }

  // In a guest's memory every address is named, zero too.
  if (!requestedStart && !space_->isGuest()) {
    // Choose the address first: the record stores the pageset offset relative to address zero,
    // which depends on the address.
    auto address = mappings_.findFree(rounded, kPageSize, kPageSize);
    if (!address) {
      return 0;
    }

    // Registered in the reverse map before the span is installed, so reclaim never misses a
    // mapping.
    if (!rememberMapping(pageset, image, writable(maximumPermissions))) {
      throw BusyException();
    }
    mappings_.allocateAt(address, rounded,
                         Mapping{Kind::kPageset, permissions, maximumPermissions, cache,
                                 std::move(pageset), pagesetOffset - address, image});

    return address;
  }

  if (requestedStart % kPageSize) {
    throw InvalidParameterException();
  }

  // Checked before allocateAt, which rejects both this and an overlap, so the caller can
  // distinguish a range outside the reservation from one that is inside but in use.
  if ((requestedStart < start_) || (requestedStart >= limit_) ||
      (rounded > limit_ - requestedStart)) {
    throw OutOfBoundsException();
  }

  // Only where the guest's addresses and the pageset's offsets are aligned alike can an entry map a
  // block of it.
  if (space_->isGuest() && guestBlocksSupported(cache) &&
      !((pagesetOffset - requestedStart) % kMediumPageSize)) {
    pageset->preferBlocks();
  }

  // A refused overlap below leaves the entry counting what it asked for until the reservation next
  // releases a span of the pageset or goes, which can only refuse more than it needs to.
  if (!rememberMapping(pageset, image, writable(maximumPermissions))) {
    throw BusyException();
  }

  // Mapping the same part of the same pageset the same way over addresses that already show it is
  // not a conflict: the payloads are equal, so allocateAt leaves them alone.
  if (!mappings_.allocateAt(requestedStart, rounded,
                            Mapping{Kind::kPageset, permissions, maximumPermissions, cache,
                                    std::move(pageset), pagesetOffset - requestedStart, image})) {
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
  std::vector<Spans::Span> replacements;

  // Check coverage and every ceiling before building the new table. A hole means the range is not
  // fully mapped; a ceiling violation is refused before any span changes.
  for (const auto &span : mappings_.within(start, limit)) {
    if (span.limit <= cursor) {
      continue;
    }
    if ((span.start > cursor) || (cursor == limit)) {
      break;
    }

    auto from = cursor;
    auto to = std::min(span.limit, limit);
    if (requested & ~permissionBits(span.payload.maximumPermissions)) {
      throw AccessDeniedException();
    }

    auto replacement = span.payload;
    replacement.permissions = permissions;
    replacements.push_back({from, to, std::move(replacement)});
    cursor = to;
  }

  if (cursor != limit) {
    return false;
  }

  // The replacement is applied transactionally. After this, every step below edits an existing
  // entry or invalidates translations, and cannot fail.
  mappings_.replace(start, rounded, replacements);

  // A block is mapped again with the new permissions, or in pages if they now differ within it.
  if (space_->isGuest()) {
    space_->removePages(dropGuestBlocks(space_->tables(), start, rounded));
  }

  for (const auto &span : replacements) {
    protectUserPages(space_->tables(), reinterpret_cast<void *>(span.start),
                     span.limit - span.start, permissions, span.payload.cache,
                     span.payload.kind == Kind::kCopyOnWrite);
  }

  return true;
}

void Vmar::privatise(uintptr_t start, size_t size, const Mapping &anonymous) {
  auto limit = start + size;

  // Compute the non-anonymous spans the range will contain, in address order, before writing any
  // record, so every refusal happens before anything changes.
  std::vector<Local> locals;

  for (const auto &span : mappings_.within(start, limit)) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from >= to) {
      continue;
    }

    switch (span.payload.kind) {
    case Kind::kAnonymous:
    case Kind::kCopyOnWrite:
      // Existing local memory is kept as is, including its permissions and ceiling: vmarAlloc fills
      // holes, and vmarProtect is what changes an existing mapping. A pending copy-on-write span
      // keeps its pageset and offset.
      locals.push_back(Local{from, to, span.payload});
      break;

    case Kind::kPageset:
      // A mapping created writable shows memory that others may write, and a private copy would
      // stop showing their writes. The immutable ceiling decides, not the current protection.
      if (writable(span.payload.maximumPermissions)) {
        throw InvalidOperationException();
      }

      // Copies are made through the direct map, which only covers RAM, so a pageset over non-RAM
      // memory cannot be made local. This keeps the memcpy in fault() limited to RAM.
      if (!span.payload.pageset->directMapped()) {
        throw InvalidOperationException();
      }

      // Keep the pageset and offset, since the pages are still there. Permissions and cache come
      // from the new anonymous mapping, not the pageset mapping.
      locals.push_back(Local{from, to,
                             Mapping{Kind::kCopyOnWrite, anonymous.permissions,
                                     anonymous.maximumPermissions, anonymous.cache,
                                     span.payload.pageset, span.payload.base, span.payload.image}});
      break;
    }
  }

  // No entries change. A page with no entry faults in when touched, and a read-only entry for a
  // pageset page already looks exactly like an unwritten copy-on-write page, which is what it now
  // is.
  std::vector<Spans::Span> replacements;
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

bool Vmar::decommit(uintptr_t start, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  // Refuse a hole before anything changes, as protect() does.
  auto limit = start + rounded;
  auto cursor = start;
  for (const auto &span : mappings_.within(start, limit)) {
    if (span.start > cursor) {
      break;
    }

    cursor = std::min(span.limit, limit);
  }

  if (cursor != limit) {
    return false;
  }

  // Each span's pages as release() frees them, but the records stay, so every page is produced
  // again at its next touch, with the span's current permissions. Nothing here can fail.
  for (const auto &span : mappings_.within(start, limit)) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from < to) {
      unmap(span.payload, from, to - from);
    }
  }

  space_->removePages(freeUserTables(space_->tables(), reinterpret_cast<void *>(start), rounded));
  return true;
}

bool Vmar::lazyFree(uintptr_t start, size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  // Refuse a hole, or memory that is not anonymous, before anything changes. A copy-on-write span's
  // copied pages are this address space's too, but once taken would show the pageset's page again
  // rather than zero, and a pageset's pages are not this address space's to give up.
  auto limit = start + rounded;
  auto cursor = start;
  for (const auto &span : mappings_.within(start, limit)) {
    if (span.start > cursor) {
      break;
    }

    if (span.payload.kind != Kind::kAnonymous) {
      throw InvalidOperationException();
    }

    cursor = std::min(span.limit, limit);
  }

  if (cursor != limit) {
    return false;
  }

  space_->lazyFreed(lazyFreeUserPages(space_->tables(), reinterpret_cast<void *>(start), rounded));
  return true;
}

size_t Vmar::dropLazy(size_t wanted, uintptr_t &cursor) {
  size_t freed = 0;
  for (const auto &span : mappings_.within(std::max(cursor, start_), limit_)) {
    // Only anonymous spans hold lazily freed pages; lazyFree refuses the rest.
    if (span.payload.kind != Kind::kAnonymous) {
      continue;
    }

    auto from = std::max(span.start, cursor);
    if (from >= span.limit) {
      continue;
    }

    uintptr_t stopped = span.limit;
    freed += dropLazyUserPages(space_->tables(), reinterpret_cast<void *>(from), span.limit - from,
                               wanted - freed, stopped)
                 .lazy;
    cursor = stopped;
    if (freed >= wanted) {
      return freed;
    }
  }

  cursor = limit_;
  return freed;
}

void Vmar::release(uintptr_t start, size_t size, UnmappedPagesets &unmapped) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (start % kPageSize)) {
    throw InvalidParameterException();
  }

  if ((start < start_) || (start >= limit_) || (rounded > limit_ - start)) {
    throw OutOfBoundsException();
  }

  // One span at a time, clipped to the range, since each span type releases pages differently. The
  // records are still present while this runs.
  auto limit = start + rounded;
  auto showedPageset = false;
  for (const auto &span : mappings_.within(start, limit)) {
    auto from = std::max(span.start, start);
    auto to = std::min(span.limit, limit);
    if (from < to) {
      unmap(span.payload, from, to - from);
      if (span.payload.pageset) {
        markReleased(span.payload.pageset.get());
        showedPageset = true;
      }
    }
  }

  mappings_.release(start, rounded);
  space_->removePages(freeUserTables(space_->tables(), reinterpret_cast<void *>(start), rounded));

  // A pageset this reservation stops showing stops being held by it, which is how a file a process
  // has unmapped stops being in use while the process goes on (the C library maps every file in
  // one reservation). Only pagesets the range showed are looked at, so freeing anonymous memory
  // costs nothing more.
  if (showedPageset) {
    forgetUnmapped(unmapped);
  }
}

void Vmar::markReleased(const Pageset *pageset) {
  for (auto &entry : mapped_) {
    if (entry->pageset.get() == pageset) {
      entry->examine = true;
      return;
    }
  }
}

void Vmar::forgetUnmapped(UnmappedPagesets &unmapped) {
  for (auto entry = mapped_.begin(); entry != mapped_.end();) {
    if (!(*entry)->examine) {
      ++entry;
      continue;
    }

    (*entry)->examine = false;

    // A copy-on-write span still shows the pageset's pages until each is copied, so it holds too,
    // as an image if it was made over one. Only a shared span can write the pageset.
    auto shown = false;
    auto image = false;
    auto writing = false;
    for (const auto &span : mappings_) {
      if (span.payload.pageset == (*entry)->pageset) {
        shown = true;
        image = image || span.payload.image;
        writing = writing || ((span.payload.kind == Kind::kPageset) &&
                              writable(span.payload.maximumPermissions));
      }
    }

    if (shown) {
      // Only ever fewer than before, which the pageset never refuses.
      (void)(*entry)->pageset->markMapping(**entry, image, writing);
      ++entry;
      continue;
    }

    // Erasing from a vector allocates nothing, and the list is intrusive, so nothing here can fail.
    unmapped.push_front(*entry->release());
    entry = mapped_.erase(entry);
  }
}

void Vmar::releaseAll() {
  // Walk the records rather than the whole reservation, which is mostly empty.
  for (const auto &span : mappings_) {
    unmap(span.payload, span.start, span.limit - span.start);
  }

  mappings_.reset(start_, limit_);
  space_->removePages(
      freeUserTables(space_->tables(), reinterpret_cast<void *>(start_), limit_ - start_));
}

AddressSpace &Vmar::space() const { return *space_; }

void Vmar::unmap(const Mapping &mapping, uintptr_t start, size_t size) {
  auto address = reinterpret_cast<void *>(start);
  if (space_->isGuest()) {
    space_->removePages(dropGuestBlocks(space_->tables(), start, size));
  }

  switch (mapping.kind) {
  case Kind::kAnonymous:
    space_->removePages(freeUserPages(space_->tables(), address, size));
    break;

  case Kind::kPageset:
    // Pageset pages are not this address space's to free. The pageset may map them elsewhere and
    // frees them itself when nothing refers to it.
    space_->removePages(unmapUserPages(space_->tables(), address, size));
    break;

  case Kind::kCopyOnWrite:
    // A copy-on-write span mixes copied pages and pageset pages; each entry's copied bit says
    // which.
    space_->removePages(freeCopiedUserPages(space_->tables(), address, size));
    break;
  }
}

uintptr_t Vmar::start() const { return start_; }
} // namespace desktop::kernel
