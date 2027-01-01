/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <base/system/pageset.h>
#include <bit>
#include <cstring>
#include <kernel/address_space.h>
#include <kernel/compress.h>
#include <kernel/guest_blocks.h>
#include <kernel/pager.h>
#include <kernel/pageset.h>
#include <kernel/port.h>
#include <kernel/processor.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <limits>
#include <utility>

namespace desktop::kernel {
namespace {

// Every pageset a pager fills, which is every page in the system that can be reclaimed.
//
// A global list rather than a walk of the pagers, since reclaim wants pages. Its lock is never
// taken while holding another: the sweep copies the list and releases the lock before doing
// anything else.
//
// An empty intrusive list allocates nothing and cannot throw, but the analyser cannot see that
// through boost's constructor.
//
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
boost::intrusive::list<Pageset, boost::intrusive::base_hook<ReclaimHook>> Reclaimable;

// Pages held by pagesets on that list: the size of the file cache. Of those, the dirty ones, which
// a sweep cannot recover until the pager collects them.
std::atomic<uint64_t> CachedPages;
std::atomic<uint64_t> DirtyPages;

// How many pages are dirtied between looks at whether memory is short, since looking costs more
// than all else that dirtying one does.
constexpr uint64_t kDirtyLook = 64;

size_t ReclaimableCount = 0;
Spinlock ReclaimLock{"pageset reclaim list"};

// Every pageset the kernel fills with zeroes, which is every page that can be compressed. Kept
// separate from the list above because a sweep walks the two in order.
//
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
boost::intrusive::list<Pageset, boost::intrusive::base_hook<CompressHook>> Compressible;
size_t CompressibleCount = 0;
Spinlock CompressLock{"pageset compression"};

// A pageset's fault, for a system call that must not fail while there is memory to take back: a
// thread's own fault reclaims and tries again the same way. Call without holding locks.
PagesetFault faultReclaiming(Pageset &pageset, size_t offset, bool write, bool allowPager) {
  for (;;) {
    try {
      return pageset.fault(offset, write, allowPager);
    } catch (const OutOfMemoryException &) {
      if (!reclaimForAllocation()) {
        throw;
      }
    } catch (const std::bad_alloc &) {
      // The same shortage through the kernel heap, which grows from the same pages.
      if (!reclaimForAllocation()) {
        throw;
      }
    }
  }
}
} // namespace

// Where a pageset joins the list decides which of those reclaimPages ranks the same goes first. A
// sweep moves what it took to the back, so this only sets the initial order.
void reclaimableAdd(Pageset &pageset, bool first) {
  Spinlock::Region lock(ReclaimLock);
  if (first) {
    Reclaimable.push_front(pageset);
  } else {
    Reclaimable.push_back(pageset);
  }

  ++ReclaimableCount;
}

// Moves a pageset to the back so the next sweep starts elsewhere.
//
// Otherwise a sweep would always start with the same one of those ranked the same and stop once
// satisfied, repeatedly stripping it while the rest kept everything. This is the list-level
// equivalent of the cursor in Pageset::reclaimSome.
void reclaimableRotate(Pageset &pageset) {
  Spinlock::Region lock(ReclaimLock);
  if (pageset.ReclaimHook::is_linked()) {
    Reclaimable.erase(Reclaimable.iterator_to(pageset));
    Reclaimable.push_back(pageset);
  }
}

void reclaimableRemove(Pageset &pageset) {
  Spinlock::Region lock(ReclaimLock);
  if (pageset.ReclaimHook::is_linked()) {
    Reclaimable.erase(Reclaimable.iterator_to(pageset));
    --ReclaimableCount;
  }
}

uint64_t cachedPageCount() { return CachedPages.load(std::memory_order_relaxed); }

uint64_t dirtyPageCount() { return DirtyPages.load(std::memory_order_relaxed); }

uint64_t cleanCachedPageCount() {
  // Read separately, so a page collected between the two can make more dirty pages than cached.
  auto cached = cachedPageCount();
  return cached - std::min(cached, dirtyPageCount());
}

size_t reclaimableCopy(std::vector<PagesetRef> &into) {
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(ReclaimLock);
      wanted = ReclaimableCount;
      if (into.capacity() >= wanted) {
        // A pageset whose last reference is gone is waiting in its destructor to leave the list.
        for (auto &pageset : Reclaimable) {
          if (pageset.tryReference()) {
            into.emplace_back(&pageset, false);
          }
        }

        return into.size();
      }
    }

    into.reserve(wanted + 4);
  }
}

// The same operations for the compress list. A pageset joins it at creation and leaves at
// destruction. Whether a sweep may compress it is decided by compressSome, so an offered pageset
// stays on the list and is skipped.
void compressibleAdd(Pageset &pageset) {
  Spinlock::Region lock(CompressLock);
  Compressible.push_back(pageset);
  ++CompressibleCount;
}

void compressibleRotate(Pageset &pageset) {
  Spinlock::Region lock(CompressLock);
  if (pageset.CompressHook::is_linked()) {
    Compressible.erase(Compressible.iterator_to(pageset));
    Compressible.push_back(pageset);
  }
}

void compressibleRemove(Pageset &pageset) {
  Spinlock::Region lock(CompressLock);
  if (pageset.CompressHook::is_linked()) {
    Compressible.erase(Compressible.iterator_to(pageset));
    --CompressibleCount;
  }
}

size_t compressibleCopy(std::vector<PagesetRef> &into) {
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(CompressLock);
      wanted = CompressibleCount;
      if (into.capacity() >= wanted) {
        for (auto &pageset : Compressible) {
          if (pageset.tryReference()) {
            into.emplace_back(&pageset, false);
          }
        }

        return into.size();
      }
    }

    into.reserve(wanted + 4);
  }
}

Pageset::Pageset(Source source, Ownership ownership, size_t size, bool directMapped,
                 physaddr_t base, physaddr_t initial, std::shared_ptr<PagerState> pager,
                 uintptr_t key, PagerRequestRef completion)
    : Object(Wait::kNone, pager ? kSignalUnused : 0, pager ? kSignalUnused : 0), size_(size),
      source_(source), ownership_(ownership), directMapped_(directMapped), base_(base),
      slots_(size / kPageSize, initial, kAllocated, countTable, this), pager_(std::move(pager)),
      key_(key), completion_(std::move(completion)) {}

void Pageset::countTable(void *pageset, int64_t pages) {
  auto &counted = *static_cast<Pageset *>(pageset);
  counted.tablePages_ += static_cast<uint64_t>(pages);
  MemoryAccount::countKernel(counted.payer_.get(), pages * static_cast<int64_t>(kPageSize));
}

// No locking: this runs when the last reference is gone, and mappings hold references, so there is
// no fault to race and no page table still using these pages.
void Pageset::fillInfo(ObjectInfo &info) {
  auto &into = info.pageset;
  switch (source_) {
  case Source::kZero:
    // Pinned pages are present from creation and never move, which is what kPhysical promises.
    into.source = pinned_ ? PagesetSource::kPhysical : PagesetSource::kAnonymous;
    break;
  case Source::kFixed:
    into.source = PagesetSource::kPhysical;
    break;
  case Source::kPager:
    into.source = PagesetSource::kPager;
    break;
  }

  uint32_t flags = 0;
  if (revocable_) {
    flags |= kPagesetRevocable;
  }
  if (!pinned()) {
    flags |= kPagesetResizable;
  }
  if (revoked()) {
    flags |= kPagesetRevoked;
  }
  if (cacheFixed_) {
    flags |= kPagesetCacheFixed;
  }
  into.cache = requiredCache_;

  // The size grows, the volatile flag changes and pages come and go under this lock, so all are
  // read as of one moment.
  Spinlock::Region lock(pagesLock_);
  into.size = size_;
  if (volatile_) {
    flags |= kPagesetVolatile;
  }
  into.flags = flags;
  if ((into.source == PagesetSource::kAnonymous) &&
      hasRights(info.rights.as<PagesetRights>(), PagesetRights::kRead)) {
    into.residentPages = chargedPages_;
    into.compressedPages = chargedCompressed_;
  }
}

uint64_t Pageset::tablePages() {
  Spinlock::Region lock(pagesLock_);
  return tablePages_;
}

Pageset::~Pageset() {
  reclaimableRemove(*this);
  compressibleRemove(*this);

  // Off its source's list of views, unless createView refused it before linking it. Its own views
  // each held it, so it has none.
  assert(views_.empty());
  if (viewOf_) {
    Spinlock::Region lock(viewOf_->mappingsLock_);
    if (PagesetViewHook::is_linked()) {
      viewOf_->views_.erase(viewOf_->views_.iterator_to(*this));
    }
  }

  // Off its account's list before anything is freed. An account closing at the same moment may have
  // taken it off already; it leaves the counts to this.
  {
    Spinlock::Region lock(ChargeLock);
    if (ChargeHook::is_linked()) {
      payer_->pagesets_.erase(payer_->pagesets_.iterator_to(*this));
    }
  }

  // No lock: nothing else can reach this pageset, so nothing else can move its charge.
  MemoryAccount::count(payer_.get(), -static_cast<int64_t>(chargedPages_),
                       -static_cast<int64_t>(chargedCompressed_),
                       -static_cast<int64_t>(chargedCompressedBytes_));

  if (pager_ && PagerPagesetHook::is_linked()) {
    detach(published_);
    pager_->remove(*this);
  }

  // The detach above finished every outstanding request; this only drops the list's references.
  while (!outstanding_.empty()) {
    auto &request = outstanding_.front();
    outstanding_.pop_front();
    intrusive_ptr_release(&request);
  }

  switch (ownership_) {
  case Ownership::kNothing:
    break;

  case Ownership::kPages: {
    // Only stored slots can hold anything to free: a span sharing one entry holds a non-page state.
    // Clearing frees the table's nodes too, whose charge countTable takes back.
    uint64_t held = 0;
    uint64_t dirty = 0;
    slots_.clear([&](physaddr_t slot) {
      if (present(slot)) {
        freePage(frameOf(slot));
        ++held;
        dirty += (tracksWrites() && (slot & kDirty)) ? 1 : 0;
        return;
      }

      // A compressing page still owns its frame (the compressor is reading it and has stored
      // nothing). A compressed page owns a compressed block instead. Both are freed with the
      // pageset.
      switch (tagOf(slot)) {
      case kCompressing:
        freePage(frameOf(slot));
        break;

      case kCompressed:
        releaseCompressedPage(slot >> kHandleShift);
        break;

      default:
        break;
      }
    });

    // Counted in one step rather than through writeSlot, since the table is being destroyed.
    if (reclaimable()) {
      CachedPages.fetch_sub(held, std::memory_order_relaxed);
    }
    DirtyPages.fetch_sub(dirty, std::memory_order_relaxed);
    break;
  }

  case Ownership::kBlock:
    // One call frees the whole block: its size was recorded at the block's address when it was
    // allocated.
    freePage(base_);
    break;
  }
}

size_t Pageset::roundSize(size_t size) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size)) {
    throw InvalidParameterException();
  }

  return rounded;
}

PagesetRef Pageset::createAnonymous(size_t size) {
  auto created = (new Pageset(Source::kZero, Ownership::kPages, roundSize(size), true, 0,
                              kUnallocated, nullptr, 0, nullptr))
                     ->makeShared<Pageset>();

  // On the compress list for its whole life. While empty it costs a sweep one look at an empty
  // table, which is cheaper than tracking when it becomes worth compressing.
  compressibleAdd(*created);
  return created;
}

PagesetRef Pageset::createPhysical(physaddr_t address, size_t size) {
  if (address % kPageSize) {
    throw InvalidParameterException();
  }

  auto rounded = roundSize(size);

  // Reject a range that wraps past the end of the address space. Written as a subtraction so the
  // check cannot wrap.
  if (rounded > std::numeric_limits<physaddr_t>::max() - address) {
    throw OutOfBoundsException();
  }

  // Checks only the first and last page. A range with RAM at either end is treated as direct-mapped
  // even if the middle is a hole, which refuses more than necessary rather than allowing a second,
  // non write-back view of memory the kernel maps write-back. Computed once at creation, since it
  // walks the page database and cannot change.
  auto reached = isPhysicalMemory(address) || isPhysicalMemory(address + rounded - 1);

  return (new Pageset(Source::kFixed, Ownership::kNothing, rounded, reached, address, kUnallocated,
                      nullptr, 0, nullptr))
      ->makeShared<Pageset>();
}

PagesetRef Pageset::createPhysicalView(physaddr_t address, size_t size, MemoryCache cache) {
  auto created = createPhysical(address, size);
  created->cacheFixed_ = true;
  created->requiredCache_ = cache;
  return created;
}

PagesetRef Pageset::createView(Pageset &source, size_t offset, size_t size, MemoryCache cache) {
  // Only a range the pageset does not own: a view of a contiguous block would outlive the block's
  // owner and keep its address after the allocator handed it to someone else.
  if ((source.source_ != Source::kFixed) || (source.ownership_ != Ownership::kNothing) ||
      !source.allowsCache(cache) || (offset % kPageSize) ||
      (source.viewDepth_ >= kPagesetViewDepth)) {
    throw InvalidParameterException();
  }

  auto rounded = roundSize(size);
  if ((offset >= source.size_) || (rounded > source.size_ - offset)) {
    throw OutOfBoundsException();
  }

  auto created = createPhysicalView(source.base_ + offset, rounded, cache);
  created->viewOf_ = &source;
  created->viewDepth_ = source.viewDepth_ + 1;

  // Checked under the lock revokeAll collects views under, and revokeAll marks the source revoked
  // before taking it, so a revoke running now either finds this view or has already refused it.
  bool linked = false;
  {
    Spinlock::Region lock(source.mappingsLock_);
    if (!source.revoked()) {
      source.views_.push_back(*created);
      linked = true;
    }
  }

  if (!linked) {
    throw InvalidParameterException();
  }

  return created;
}

PagesetRef Pageset::createContiguous(size_t size, physaddr_t limit) {
  auto rounded = roundSize(size);
  auto pages = rounded / kPageSize;

  unsigned order = 0;
  while ((size_t{1} << order) < pages) {
    ++order;
  }

  // The allocator panics on an order it cannot serve; a user-mode request should not bring the
  // machine down.
  if (order > kMaxAllocationOrder) {
    throw OutOfBoundsException();
  }

  // Zeroed, since the pages may hold previous data. The size is the block's (orders round up), so
  // every page the pageset holds is described and cleared.
  auto block = bytesInOrder(order);
  auto address = allocatePages(order, true, limit);

  PagesetRef created;
  try {
    created = (new Pageset(Source::kFixed, Ownership::kBlock, block, true, address, kUnallocated,
                           nullptr, 0, nullptr))
                  ->makeShared<Pageset>();
  } catch (...) {
    freePage(address);
    throw;
  }

  // The whole block is held from the start.
  created->countCharge(static_cast<int64_t>(block / kPageSize), 0, 0);
  return created;
}

// No lock: the pages of both are all there from the start and are never changed.
bool Pageset::deviceFrames(std::vector<physaddr_t> &frames) const {
  auto contiguous = (source_ == Source::kFixed) && (ownership_ == Ownership::kBlock);
  if (!contiguous && !pinned_) {
    return false;
  }
  auto pages = size_ / kPageSize;
  frames.resize(pages);
  for (size_t i = 0; i < pages; ++i) {
    frames[i] = contiguous ? base_ + i * kPageSize : slots_.get(i);
  }
  return true;
}

PagesetRef Pageset::createScatter(size_t size, physaddr_t limit, std::vector<physaddr_t> &addresses,
                                  unsigned leastOrder) {
  auto rounded = alignUp(roundSize(size), bytesInOrder(leastOrder));
  if (rounded < size) {
    throw InvalidParameterException();
  }
  auto pages = rounded / kPageSize;

  // Create the object first so that a failure below releases it normally and its destructor frees
  // any pages already installed. No lock: nothing else can reach it yet.
  auto created = (new Pageset(Source::kZero, Ownership::kPages, rounded, true, 0, kUnallocated,
                              nullptr, 0, nullptr))
                     ->makeShared<Pageset>();
  created->pinned_ = true;
  created->reserveSlots(0, pages);

  // In the largest blocks free, up to 2 MB, each split into pages the pageset frees one at a time,
  // as TTM's pool takes a GPU buffer's pages: a device that maps 64 KB or 2 MB pages, or gathers
  // runs, finds them as far as fragmentation allows. An order that fails is not tried again; the
  // smallest blocks come through allocatePages, which may use the reserve and, for a single page,
  // drain other processors' magazines.
  constexpr unsigned kLargestOrder = 9;
  static_assert(bytesInOrder(kLargestOrder) == (size_t{2} << 20));

  assert(leastOrder <= kLargestOrder);

  auto order = kLargestOrder;
  for (size_t index = 0; index < pages;) {
    order = std::min(order, static_cast<unsigned>(std::bit_width(pages - index)) - 1);
    auto least = order == leastOrder;
    auto block = least ? allocatePages(order, true, limit) : allocateSplitPages(order, true, limit);
    if (!block) {
      --order;
      continue;
    }
    if (least && order) {
      splitPages(block, order);
    }

    for (uint32_t page = 0; page < pagesInOrder(order); ++page, ++index) {
      created->slots_.set(index, block + page * kPageSize);

      // Counted page by page, so a failure partway leaves the destructor exactly what to subtract.
      created->countCharge(1, 0, 0);
    }
  }

  // Sorting puts physically adjacent pages next to each other, so a driver can describe them as one
  // DMA run without requiring a contiguous allocation.
  addresses.resize(pages);
  for (size_t index = 0; index < pages; ++index) {
    addresses[index] = created->slots_.get(index);
  }

  // A heap sort, whose stack use does not grow with the count. std::sort's introsort recurses up to
  // twice the count's base-2 logarithm deep, and each of its frames here is about 670 bytes: the
  // pages of one 4K window's GPU buffer, about 8,000, allow 24 levels, the whole of a 16 KB kernel
  // stack. A GPU driver allocating such buffers for Chromium overflowed one on the laptop.
  std::ranges::make_heap(addresses);
  std::ranges::sort_heap(addresses);
  for (size_t index = 0; index < pages; ++index) {
    created->slots_.set(index, addresses[index]);
  }

  return created;
}

PagesetRef Pageset::createPaged(const std::shared_ptr<PagerState> &pager, uintptr_t key,
                                size_t size) {
  auto rounded = roundSize(size);
  auto port = pager->port();
  if (!port) {
    throw InvalidOperationException();
  }

  // Every offset exists from the start; the pager decides which pages are present, so allocate()
  // has nothing to do.
  auto completion = PagerRequest::create(std::move(port), key, PagerCommand::kComplete, 0, 0, 0);

  auto created = (new Pageset(Source::kPager, Ownership::kPages, rounded, true, 0, kAllocated,
                              pager, key, std::move(completion)))
                     ->makeShared<Pageset>();

  pager->attach(*created);

  // The only kind whose pages can be reclaimed, so the only kind the sweep needs to know about.
  reclaimableAdd(*created, false);
  return created;
}

std::pair<size_t, size_t> Pageset::pageRange(size_t offset, size_t size) const {
  if (!size || (offset % kPageSize) || (size % kPageSize)) {
    throw InvalidParameterException();
  }

  // Arranged so neither comparison can wrap for a request larger than the pageset.
  if ((offset >= size_) || (size > size_ - offset)) {
    throw OutOfBoundsException();
  }

  return {offset / kPageSize, size / kPageSize};
}

void Pageset::allocate(size_t offset, size_t size) {
  auto [first, count] = pageRange(offset, roundSize(size));

  // Every page of a fixed or pinned pageset is already present.
  if (pinned()) {
    return;
  }

  // Claiming changes no page, so nothing writeSlot counts. A span of unclaimed pages becomes a span
  // of claimed ones in one entry; only the range's ends can need nodes, and the fill throws before
  // claiming anything if those cannot be had.
  Spinlock::Region lock(pagesLock_);
  slots_.fill(first, count, kUnallocated, kAllocated);
}

PagesetMapping::~PagesetMapping() {
  if (pageset) {
    pageset->detachMapping(*this);
  }
}

bool Pageset::countMappingLocked(PagesetMapping &mapping, bool image, bool writable) {
  auto images = imageMappings_ - (mapping.image ? 1 : 0) + (image ? 1 : 0);
  auto writers = writableMappings_ - (mapping.writable ? 1 : 0) + (writable ? 1 : 0);
  if (images && writers) {
    return false;
  }

  imageMappings_ = images;
  writableMappings_ = writers;
  mapping.image = image;
  mapping.writable = writable;
  return true;
}

bool Pageset::markMapping(PagesetMapping &mapping, bool image, bool writable) {
  Spinlock::Region lock(mappingsLock_);
  return countMappingLocked(mapping, image, writable);
}

bool Pageset::attachMapping(PagesetMapping &mapping, bool image, bool writable) {
  {
    Spinlock::Region lock(mappingsLock_);
    if (!countMappingLocked(mapping, image, writable)) {
      return false;
    }
    mappings_.push_back(mapping);
    ++mappingCount_;
  }

  // Under the region lock, but a hold only clears kSignalUnused, which owes no watcher a packet, so
  // nothing is delivered here.
  hold();
  return true;
}

void Pageset::detachMapping(PagesetMapping &mapping) {
  bool attached = false;
  {
    Spinlock::Region lock(mappingsLock_);
    if (mapping.PagesetMappingHook::is_linked()) {
      (void)countMappingLocked(mapping, false, false);
      mappings_.erase(mappings_.iterator_to(mapping));
      --mappingCount_;
      attached = true;
      if (pager_ && mappings_.empty()) {
        unmapped_ = sweepClock();
      }
    }
  }

  if (attached) {
    release();
  }
}

void Pageset::handleOpened(HandleRights rights) {
  if (!hasRights(rights, HandleRights(PagesetRights::kPager))) {
    hold();
  }
}

void Pageset::handleClosed(HandleRights rights) {
  if (!hasRights(rights, HandleRights(PagesetRights::kPager))) {
    release();
  }
}

void Pageset::hold() {
  if (!pager_) {
    return;
  }

  Notifications pending;
  {
    Spinlock::Region lock(lock_);
    if (++holds_ == 1) {
      changeSignalsLocked(kSignalUnused, 0, pending);
    }
  }

  pending.flush();
}

void Pageset::release() {
  if (!pager_) {
    return;
  }

  Notifications pending;
  {
    Spinlock::Region lock(lock_);
    if (--holds_ == 0) {
      changeSignalsLocked(0, kSignalUnused, pending);
    }
  }

  pending.flush();
}

void Pageset::mappers(std::vector<VmarRef> &into) {
  // Copied out so the lock can be released, since the caller takes region locks and this lock is
  // taken inside them. Sized outside the lock (no allocating under a spinlock) and retried if the
  // list grew in between.
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(mappingsLock_);
      wanted = mappingCount_;
      if (into.capacity() >= wanted) {
        // A reservation whose last reference is gone is waiting in its destructor to detach, and
        // must be skipped rather than referenced again. Its pages are unmapped with it.
        for (auto &mapping : mappings_) {
          if (mapping.vmar->tryReference()) {
            into.emplace_back(mapping.vmar, false);
          }
        }

        return;
      }
    }

    into.reserve(wanted + 4);
  }
}

Pageset::GuestUse Pageset::guestUse() {
  auto use = GuestUse::kNone;
  Spinlock::Region lock(mappingsLock_);
  for (auto &mapping : mappings_) {
    // The reservation and its address space are alive while the entry is listed: ~Vmar takes its
    // entries off before its members go.
    auto &space = mapping.vmar->space();
    if (!space.isGuest()) {
      continue;
    }

    // The clock is read only here: the boot's compression self test runs before it is set up, and
    // no guest exists then. The stamp is read first, and is added to rather than subtracted from,
    // since another processor may stamp a later time meanwhile.
    auto entered = space.guestEntered();
    if (entered + kGuestIdle > getMonotonicTicks()) {
      return GuestUse::kRunning;
    }
    use = GuestUse::kIdle;
  }

  return use;
}

uint64_t Pageset::takeAccesses(size_t first, const physaddr_t *frames, size_t count,
                               uint64_t since) {
  std::vector<VmarRef> walking;
  mappers(walking);

  uint64_t used = 0;
  for (const auto &vmar : walking) {
    auto &space = vmar->space();
    if (!space.isGuest() && space.ranSince(since)) {
      used |= space.takeAccessesIn(*vmar, *this, first * kPageSize, frames, count);
    }
  }

  return used;
}

void Pageset::views(std::vector<PagesetRef> &into) {
  // Sized outside the lock and retried if views were made in between, as mappers() does.
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(mappingsLock_);
      wanted = views_.size();
      if (into.capacity() >= wanted) {
        // A view whose last reference is gone is waiting in its destructor to leave the list, and
        // nothing reaches its memory any more: its mappings, its handles and its own views each
        // held a reference.
        for (auto &view : views_) {
          if (view.tryReference()) {
            into.emplace_back(&view, false);
          }
        }

        return;
      }
    }

    into.reserve(wanted + 4);
  }
}

void Pageset::revoke(size_t offset, physaddr_t frame) {
  std::vector<VmarRef> walking;
  mappers(walking);

  // Each reservation is referenced above, so none can be destroyed after the list lock is released.
  for (const auto &vmar : walking) {
    vmar->space().revokeIn(*vmar, *this, offset, frame);
  }
}

void Pageset::revokeRun(size_t offset, const physaddr_t *frames, size_t count) {
  std::vector<VmarRef> walking;
  mappers(walking);

  for (const auto &vmar : walking) {
    vmar->space().revokeRunIn(*vmar, *this, offset, frames, count);
  }
}

void Pageset::writeProtect(size_t offset, physaddr_t frame) {
  std::vector<VmarRef> walking;
  mappers(walking);

  for (const auto &vmar : walking) {
    vmar->space().writeProtectIn(*vmar, *this, offset, frame);
  }
}

PagerRequest *Pageset::requestFor(size_t at, PagerCommand command) const {
  for (auto request = outstanding_.rbegin(); request != outstanding_.rend(); ++request) {
    if ((request->command() == command) && request->covers(at)) {
      return const_cast<PagerRequest *>(&*request);
    }
  }

  return nullptr;
}

// One run of offsets can be covered by both a read request and a write request: after a read has
// answered some pages, those may be written while the rest are still outstanding. So a slot's
// request depends on the command as well as the offset.
bool Pageset::awaiting(physaddr_t slot, PagerCommand command) {
  switch (command) {
  case PagerCommand::kRead:
    return tagOf(slot) == kPending;

  case PagerCommand::kWrite:
    return present(slot) && (slot & kWriting);

  case PagerCommand::kComplete:
    return false;
  }

  return false;
}

void Pageset::finish(FinishedRequests &finished) {
  while (!finished.empty()) {
    auto &request = finished.front();
    finished.pop_front();
    request.finish();
    intrusive_ptr_release(&request);
  }
}

PagesetFault Pageset::faultAhead(size_t offset) {
  // Only a zero-filled pageset compresses, so every other kind, and the cases fault() refuses
  // before looking at a slot, are fault()'s read without the pager.
  if ((source_ != Source::kZero) || revoked() || (offset >= size_)) {
    return fault(offset, false, false);
  }

  auto index = offset / kPageSize;
  Spinlock::Region lock(pagesLock_);
  auto slot = slots_.get(index);
  if (!present(slot) && ((tagOf(slot) == kCompressed) || (tagOf(slot) == kCompressing))) {
    return {PagesetFault::Kind::kAbsent};
  }

  // One page of an untouched block would keep the rest from being produced with it.
  if ((slot == kAllocated) && wantsBlockLocked(index)) {
    return {PagesetFault::Kind::kAbsent};
  }

  return produce(index, false);
}

bool Pageset::blockBlank(size_t first) const {
  if (first + kBlockPages > size_ / kPageSize) {
    return false;
  }

  auto blank = false;
  slots_.visit(first, kBlockPages, [&blank](size_t, size_t pages, physaddr_t slot) {
    blank = (pages == kBlockPages) && (slot == kAllocated);
    return false;
  });
  return blank;
}

bool Pageset::wantsBlockLocked(size_t index) const {
  return prefersBlocks_.load(std::memory_order_relaxed) && (source_ == Source::kZero) && !pinned_ &&
         !volatile_ && !revoked() && (memoryPressure() == MemoryPressure::kNormal) &&
         blockBlank(index - index % kBlockPages);
}

bool Pageset::blockWanted(size_t offset) {
  Spinlock::Region lock(pagesLock_);
  return wantsBlockLocked(offset / kPageSize);
}

void Pageset::produceBlock(size_t offset) {
  constexpr unsigned kBlockOrder = std::countr_zero(kBlockPages);
  auto base = allocateSplitPages(kBlockOrder, true);
  if (!base) {
    return;
  }

  auto produced = false;
  try {
    Spinlock::Region lock(pagesLock_);
    auto index = offset / kPageSize;
    if (wantsBlockLocked(index)) {
      auto first = index - index % kBlockPages;
      reserveSlots(first, kBlockPages);
      for (size_t i = 0; i < kBlockPages; ++i) {
        slots_.set(first + i, base + i * kPageSize);
      }

      // In one step rather than through writeSlot, whose other count is of reclaimable pages.
      countCharge(kBlockPages, 0, 0);
      produced = true;
    }
  } catch (const OutOfMemoryException &) {
    // No page for the slot table, which a fault for one page then reports or makes room for.
  }

  for (size_t i = 0; !produced && (i < kBlockPages); ++i) {
    freePage(base + i * kPageSize);
  }
}

physaddr_t Pageset::block(size_t offset) {
  assert(!(offset % kMediumPageSize));
  if ((source_ == Source::kPager) || revoked()) {
    return 0;
  }

  if (source_ == Source::kFixed) {
    auto base = base_ + offset;
    return ((offset + kMediumPageSize <= size_) && !(base % kMediumPageSize)) ? base : 0;
  }

  auto first = offset / kPageSize;
  Spinlock::Region lock(pagesLock_);
  if (first + kBlockPages > size_ / kPageSize) {
    return 0;
  }

  // Most that are not a block fail at their first page.
  auto base = slots_.get(first);
  if (!present(base) || (frameOf(base) % kMediumPageSize)) {
    return 0;
  }
  base = frameOf(base);
  auto contiguous = slots_.visit(first, kBlockPages, [&](size_t index, size_t, physaddr_t slot) {
    return present(slot) && (frameOf(slot) == base + (index - first) * kPageSize);
  });
  return contiguous ? base : 0;
}

SystemCallError Pageset::write(size_t offset, const void *source, size_t length) {
  if ((offset >= size_) || (offset % kPageSize + length > kPageSize)) {
    throw InvalidParameterException();
  }

  // Through the direct map, which mappings of this memory must match.
  if (!directMapped_) {
    return SystemCallError::kInvalid;
  }

  // Counted as a writable mapping while it copies, so it is refused while a program's image shows
  // the pageset, and no image can be mapped meanwhile. See countMappingLocked.
  {
    Spinlock::Region lock(mappingsLock_);
    if (imageMappings_) {
      return SystemCallError::kBusy;
    }
    ++writableMappings_;
  }

  struct Writing {
    Pageset &pageset;
    ~Writing() {
      Spinlock::Region lock(pageset.mappingsLock_);
      --pageset.writableMappings_;
    }
  } writing{*this};

  // The page's own offset, as a mapping's fault passes: a request starts where its fault did, and a
  // page finds the request covering it by its offset.
  auto index = offset / kPageSize;
  for (;;) {
    auto answer = faultReclaiming(*this, index * kPageSize, true, true);
    if (answer.kind == PagesetFault::Kind::kReady) {
      auto *at = addPtr(physicalAddressToVirtual(answer.physical), offset % kPageSize);
      if (source_ == Source::kFixed) {
        memcpy(at, source, length);
        return SystemCallError::kSuccess;
      }

      // Copied under the lock, once the page fault() produced is seen to be still there and still
      // writable: reclaim and discard take a page out of its slot under it, and collect() takes a
      // page's grant back under it before copying it out, so a page collected since must be granted
      // again.
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_.get(index);
      if (present(slot) && (frameOf(slot) == answer.physical) &&
          (!tracksWrites() || writable(slot))) {
        memcpy(at, source, length);
        changes_.fetch_add(1, std::memory_order_relaxed);
        return SystemCallError::kSuccess;
      }
      continue;
    }

    if (answer.kind == PagesetFault::Kind::kAbsent) {
      return SystemCallError::kOutOfBounds;
    }
    if (answer.kind == PagesetFault::Kind::kFailed) {
      return answer.error;
    }

    // As AddressSpace::fault waits for a store's request, minus the mapping, and including a thread
    // serving a pager, as a store's fault does.
    if (!answer.request) {
      continue;
    }

    answer.request->announce();
    if (!answer.request->wait()) {
      return SystemCallError::kCanceled;
    }
    if (auto refused = answer.request->error(index * kPageSize);
        refused != SystemCallError::kSuccess) {
      return refused;
    }
  }
}

PagesetFault Pageset::fault(size_t offset, bool write, bool allowPager, size_t window) {
  if (revoked()) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // A mapping cannot reach past the end of what it maps, so this only guards against bugs
  // elsewhere.
  if (offset >= size_) {
    return {PagesetFault::Kind::kAbsent};
  }

  auto index = offset / kPageSize;

  // Fixed pagesets: every page is present and computed directly, with no table or lock.
  if (source_ == Source::kFixed) {
    return {PagesetFault::Kind::kReady, base_ + index * kPageSize, nullptr,
            SystemCallError::kSuccess, true};
  }

  if (source_ == Source::kZero) {
    Spinlock::Region lock(pagesLock_);
    return produce(index, false);
  }

  // A page the pager has not been asked about needs a request, and creating one allocates. So the
  // run is computed here, the request is created outside the lock, and what it actually claims is
  // settled after the lock is retaken.
  //
  // Missing pages and present pages that are not yet writable both take this path.
  auto command = PagerCommand::kRead;
  size_t run = 0;
  auto first = index;
  {
    Spinlock::Region lock(pagesLock_);
    auto answer = produce(index, write);
    if ((answer.kind != PagesetFault::Kind::kWait) || answer.request || !allowPager) {
      return answer;
    }

    if (present(slots_.get(index))) {
      command = PagerCommand::kWrite;
      run = unbackedRun(index);
    } else if (window) {
      auto [start, length] = missingWindow(index, window);
      first = start;
      run = length;
    } else {
      run = missingRun(index);
    }
  }

  auto port = pager_->port();
  if (!port) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // Pages per request. The run is capped at kFaultRun, so sequential reads cost one round trip per
  // 64 KB, or at an image mapping's window, and the kernel reads no further ahead; a pager may, by
  // supplying more than was asked for, as the file system library does for a format that asks
  // (services/files.md#reading-ahead).
  traceCounter(TraceCategory::kPager, "pagerRun", run);

  auto candidate = PagerRequest::create(std::move(port), key_, command, first * kPageSize,
                                        run * kPageSize, index * kPageSize);

  Spinlock::Region lock(pagesLock_);
  if (detached_) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // A window's pages before the fault may have been claimed by another fault meanwhile, which would
  // leave the run claimed below short of this one's page. It then starts at the fault, as a run
  // without a window does.
  for (auto at = first; at < index; ++at) {
    if (slots_.get(at) != kAllocated) {
      run -= index - first;
      first = index;
      candidate->startAt(first * kPageSize);
      break;
    }
  }

  // Claim only the pages still unrequested, which may be fewer than the run if another fault
  // claimed some in the meantime. The request is shortened to what it claimed, since that decides
  // when it is finished.
  size_t claimed = 0;
  if (command == PagerCommand::kWrite) {
    // Present pages, which are always stored.
    for (; claimed < run; ++claimed) {
      auto slot = slots_.get(index + claimed);
      if (!present(slot) || (slot & (kBacked | kWriting))) {
        break;
      }

      writeSlot(index + claimed, slot | kWriting);
    }
  } else {
    // Unrequested pages may share an entry, so the run is given entries before any is claimed.
    reserveSlots(first, run);
    while ((claimed < run) && (slots_.get(first + claimed) == kAllocated)) {
      writeSlot(first + claimed, kPending);
      ++claimed;
    }

    if (claimed) {
      countRefetch(*this, index);
    }
  }

  if (claimed) {
    candidate->shorten(claimed * kPageSize);
    outstanding_.push_back(*candidate);

    // The list holds its own reference, since a pending slot has no room for one. Released by
    // finish() or the destructor.
    intrusive_ptr_add_ref(candidate.get());
  }

  return produce(index, write);
}

void Pageset::revokeAll() {
  // Walked again even when already revoked: an earlier revoke, of this pageset or of one it is a
  // view of, may still be removing entries, and this caller is promised they are gone when it
  // returns. Removing an entry that is already gone does nothing.
  revoked_.store(true, std::memory_order_release);

  std::vector<VmarRef> walking;
  mappers(walking);
  for (const auto &vmar : walking) {
    vmar->space().revokeAllIn(*vmar, *this);
  }

  // Then the views made of it, which show the same memory and would otherwise keep it for whoever
  // holds them. Recursion is bounded by kPagesetViewDepth.
  std::vector<PagesetRef> derived;
  views(derived);
  for (const auto &view : derived) {
    view->revokeAll();
  }
}

size_t Pageset::missingRun(size_t index) const {
  auto limit = std::min(size_ / kPageSize - index, kFaultRun);
  size_t run = 0;
  while ((run < limit) && (slots_.get(index + run) == kAllocated)) {
    ++run;
  }

  return run;
}

std::pair<size_t, size_t> Pageset::missingWindow(size_t index, size_t window) const {
  auto pages = size_ / kPageSize;
  if ((index >= pages) || (slots_.get(index) != kAllocated)) {
    return {index, 0};
  }

  auto start = index - (index % window);
  auto limit = std::min(start + window, pages);

  auto first = index;
  while ((first > start) && (slots_.get(first - 1) == kAllocated)) {
    --first;
  }

  auto end = index + 1;
  while ((end < limit) && (slots_.get(end) == kAllocated)) {
    ++end;
  }

  return {first, end - first};
}

size_t Pageset::unbackedRun(size_t index) const {
  auto limit = std::min(size_ / kPageSize - index, kFaultRun);

  // Present, not backed, and not already requested. A missing page ends the run; the reader that
  // finds it makes its own request.
  size_t run = 0;
  for (; run < limit; ++run) {
    auto slot = slots_.get(index + run);
    if (!present(slot) || (slot & (kBacked | kWriting))) {
      break;
    }
  }

  return run;
}

bool Pageset::restore(size_t index) {
  // A compressed or compressing slot holds a value of its own, so it is always stored and can be
  // written without reserving.
  auto slot = slots_.get(index);

  if (tagOf(slot) == kCompressing) {
    // The compressor has not stored anything yet. Writing the frame back undoes it: the compressor
    // rechecks the slot before installing a handle, sees the change, and discards its output.
    writeSlot(index, frameOf(slot));
    return true;
  }

  if (tagOf(slot) != kCompressed) {
    return false;
  }

  // No need to zero: expansion writes every byte. The frame is allocated before touching the slot,
  // so an allocation failure leaves the compressed page intact.
  KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "decompress");

  auto frame = allocatePage(false);
  expandCompressedPage(slot >> kHandleShift, physicalAddressToVirtual(frame));
  writeSlot(index, frame);

  // Released last, so nothing before this can fail after the block is gone.
  releaseCompressedPage(slot >> kHandleShift);
  return true;
}

PagesetFault Pageset::produce(size_t index, bool write) {
  // Restore compressed or compressing pages first, so the checks below only see the original
  // states.
  //
  // A compressing page is restored for a read as well as a write. Its compressor has unmapped it
  // everywhere and frees its frame once the page is stored, so the frame may be mapped again only
  // by cancelling the compression, which is what writing it back does.
  auto slot = slots_.get(index);
  if (!present(slot) && ((tagOf(slot) == kCompressed) || (tagOf(slot) == kCompressing))) {
    restore(index);
    slot = slots_.get(index);
  }

  if (present(slot)) {
    // A present page satisfies any read. A write to a page the pager has not approved is the second
    // kind of miss: the page stays mapped for readers and only the writer waits.
    if (write && tracksWrites() && !writable(slot)) {
      if (slot & kWriting) {
        auto *request = requestFor(index * kPageSize, PagerCommand::kWrite);
        return {PagesetFault::Kind::kWait, 0, PagerRequestRef(request)};
      }

      if (!(slot & kBacked)) {
        // A detached pageset has no pager to ask.
        if (detached_) {
          return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
        }

        // No request yet, so nothing to wait on. fault() creates one, or refuses if the caller may
        // not.
        return {PagesetFault::Kind::kWait};
      }

      // Backed and about to be written, so it no longer matches the volume.
      slot |= kDirty;
      writeSlot(index, slot);
    }

    return {PagesetFault::Kind::kReady, frameOf(slot), nullptr, SystemCallError::kSuccess,
            !tracksWrites() || writable(slot)};
  }

  switch (tagOf(slot)) {
  case kUnallocated:
    return {PagesetFault::Kind::kAbsent};

  case kAllocated:
    if (source_ == Source::kZero) {
      // Zeroed so the process cannot see previous contents. Produced under the lock so two
      // processors faulting on the same offset agree on one page instead of each allocating one and
      // leaking the other. The slot may share an entry with its claimed neighbours, so it gets one
      // of its own first, which allocates under the lock just as the page does.
      reserveSlots(index, 1);
      auto frame = allocatePage(true);
      writeSlot(index, frame);
      return {PagesetFault::Kind::kReady, frame, nullptr, SystemCallError::kSuccess, true};
    }

    // A page of a detached pageset that never arrived never will.
    if (detached_) {
      return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
    }

    // No request yet, so nothing to wait on. fault() creates one, or refuses if the caller may not.
    return {PagesetFault::Kind::kWait};

  case kPending: {
    auto *request = requestFor(index * kPageSize, PagerCommand::kRead);
    return {PagesetFault::Kind::kWait, 0, PagerRequestRef(request)};
  }

  default:
    break;
  }

  __builtin_unreachable();
}

bool Pageset::copyPage(size_t offset, void *destination) {
  if ((offset % kPageSize) || (offset >= size_)) {
    throw OutOfBoundsException();
  }

  auto page = fault(offset, false, false);
  if (page.kind != PagesetFault::Kind::kReady) {
    return false;
  }

  memcpy(destination, physicalAddressToVirtual(page.physical), kPageSize);
  return true;
}

bool Pageset::keepsInUse(size_t index, bool used, bool image) {
  auto slot = slots_.get(index);
  auto uses = (slot & kUsesMask) >> kUsesShift;

  // Straight to the table, since writeSlot's counts are of pages coming and going.
  auto count = [&](physaddr_t to) {
    if (to != uses) {
      slots_.set(index, (slot & ~kUsesMask) | (to << kUsesShift));
    }
  };

  if (used) {
    count(image ? kMostUses : std::min(uses + 1, kMostUses));
    return true;
  }

  if (!usedOften(slot)) {
    return false;
  }

  if (lapDecays_) {
    count(uses - 1);
  }
  return true;
}

void Pageset::endLap(uint64_t now) {
  // How often the counts of uses go down, in microseconds: a page of a program's stays for between
  // one and two of these once it is no longer used.
  constexpr uint64_t kDecay = 10000000;

  lapPoor_ = lapOften_ > lapExamined_ / 8 * 7;
  lapExamined_ = 0;
  lapOften_ = 0;
  lapBefore_ = lapStarted_;
  lapStarted_ = now;
  lapEnded_ = now;
  lapDecays_ = now - decayed_ >= kDecay;
  if (lapDecays_) {
    decayed_ = now;
  }
}

size_t Pageset::reclaimSome(size_t wanted, Take take, uint64_t rest, uint64_t now, size_t &budget) {
  // The time to leave a pageset whose last lap found nearly everything in regular use, in
  // microseconds.
  constexpr uint64_t kPoorRest = 5000000;

  if (!reclaimable() || !wanted) {
    return 0;
  }

  // Memory a program offered is taken whatever the program does with it.
  auto keeping = (take == Take::kUnused) && pager_;
  auto seldom = (take == Take::kSeldomUsed) && pager_;
  auto image = false;
  if (keeping) {
    Spinlock::Region lock(mappingsLock_);
    image = imageMappings_ != 0;
  }

  size_t freed = 0;
  size_t looked = 0;
  while ((freed < wanted) && budget) {
    // A run of consecutive pages from the next stored slot, with a zero frame for each to leave.
    physaddr_t frames[kReclaimRun] = {};
    size_t first = 0;
    size_t count = 0;
    uint64_t since = 0;

    {
      Spinlock::Region lock(pagesLock_);

      // An offer withdrawn since the check above. Its pages are the program's again, so the rest of
      // this pass must leave them alone. A detached pageset has no pager, so a dropped page could
      // never be fetched again.
      if (!reclaimable() || detached_) {
        break;
      }

      // Between laps, which only calls that look for pages in use make. The times are compared by
      // adding, since faults on other processors that reclaim here have each read the clock for
      // themselves.
      if (keeping && !lapStarted_) {
        lapStarted_ = now;
      }
      if (keeping && !reclaimCursor_ && lapEnded_ &&
          ((lapBefore_ + rest > now) || (lapPoor_ && (lapEnded_ + kPoorRest > now)))) {
        break;
      }

      bool wrapped = false;
      auto found = advance(reclaimCursor_, looked, first, &wrapped);
      if (wrapped && keeping) {
        endLap(now);
        reclaimCursor_ = 0;
        break;
      }
      if (!found) {
        break;
      }

      count = std::min(kReclaimRun, size_ / kPageSize - first);
      if (!keeping && !seldom) {
        count = std::min(count, wanted - freed);
      }

      for (size_t i = 0; i < count; ++i) {
        // An offered volatile page that was compressed before it was offered. Free its block as its
        // frame would be; otherwise compression would make volatile memory unreclaimable.
        auto slot = slots_.get(first + i);
        if (tagOf(slot) == kCompressed) {
          writeSlot(first + i, kAllocated);
          purged_ = true;
          releaseCompressedPage(slot >> kHandleShift);

          // Not counted: freeing a block only frees a page once the page's last block goes, so
          // counting it could tell the sweep it succeeded when it recovered nothing.
          continue;
        }

        if (droppable(slot) && !(seldom && usedOften(slot))) {
          frames[i] = frameOf(slot);
        }
      }

      // advance() counted and passed the first page; the rest of the run is examined too.
      reclaimCursor_ = first + count;
      looked += count - 1;
      budget -= std::min(budget, count);
      since = lapBefore_;
    }

    auto used = keeping ? takeAccesses(first, frames, count, since) : 0;

    size_t taken = 0;
    {
      Spinlock::Region lock(pagesLock_);
      if (!reclaimable() || detached_) {
        break;
      }

      for (size_t i = 0; i < count; ++i) {
        if (!frames[i]) {
          continue;
        }

        auto slot = slots_.get(first + i);
        auto leave = !droppable(slot) || (frameOf(slot) != frames[i]);
        if (!leave && keeping) {
          ++lapExamined_;
          leave = keepsInUse(first + i, (used >> i) & 1, image);
          lapOften_ += (leave && usedOften(slots_.get(first + i))) ? 1 : 0;
        }

        if (leave || (freed + taken == wanted)) {
          frames[i] = 0;
          continue;
        }

        // Empty the slot before unmapping. A fault in between asks the pager and gets a new page,
        // and the revoke below cannot touch it because it matches this frame. So no waiting is
        // needed.
        writeSlot(first + i, kAllocated);
        ++taken;
      }

      if (taken) {
        purged_ = true;
        revoking_ += taken;
      }
    }

    if (!taken) {
      continue;
    }

    revokeRun(first * kPageSize, frames, count);

    {
      Spinlock::Region lock(pagesLock_);
      revoking_ -= taken;
    }

    for (size_t i = 0; i < count; ++i) {
      if (frames[i]) {
        freePage(frames[i]);
        if (pager_) {
          countDrop(*this, first + i);
        }
      }
    }
    freed += taken;
  }

  return freed;
}

size_t Pageset::compressSome(size_t wanted, uint64_t now, Take take) {
  // Offered memory is left to reclaimSome, which can drop it for free.
  if (!compressible() || volatile_ || (!wanted && (take != Take::kNone))) {
    return 0;
  }

  if (!walkStarted_) {
    walkStarted_ = now;
  }

  // A running guest's memory is left to the guest, which the host asks to give memory back. Each
  // page taken from it would interrupt every processor running it and drop the cached
  // translations of all its memory. See kernel/memory/compression.md#guests.
  switch (guestUse()) {
  case GuestUse::kNone:
    break;
  case GuestUse::kIdle:
    // Unused for kGuestIdle, which the guest's entries would not say.
    take = Take::kAny;
    break;
  case GuestUse::kRunning:
    return 0;
  }

  size_t freed = 0;
  size_t looked = 0;

  // Unless any page may go, the pages last looked up in every mapping, and which were in use.
  size_t knownFrom = 0;
  size_t knownTo = 0;
  uint64_t used = 0;
  while ((freed < wanted) || (take == Take::kNone)) {
    // A run of consecutive pages from the next stored slot. A page in it that is not present is
    // left alone, with a zero frame, which revokeRun skips.
    size_t first = 0;
    size_t count = 0;
    size_t marked = 0;
    physaddr_t frames[kCompressRun] = {};
    auto retry = (walks_ % kRetryWalks) == 0;

    // Before the slots are changed, since looking a page up takes its mappings' region locks. Only
    // the sweep moves the cursor.
    if ((take != Take::kAny) && (compressCursor_ >= knownTo)) {
      physaddr_t known[kReclaimRun] = {};
      {
        Spinlock::Region lock(pagesLock_);
        auto pages = size_ / kPageSize;
        knownFrom = slots_.nextStored(std::min(compressCursor_, pages), pages);
        knownTo = std::min(knownFrom + kReclaimRun, pages);
        for (auto i = knownFrom; i < knownTo; ++i) {
          auto slot = slots_.get(i);
          known[i - knownFrom] = present(slot) ? frameOf(slot) : 0;
        }
      }

      used = (knownFrom < knownTo)
                 ? takeAccesses(knownFrom, known, knownTo - knownFrom, walkBefore_)
                 : 0;
    }

    {
      Spinlock::Region lock(pagesLock_);
      bool wrapped = false;
      auto found = advance(compressCursor_, looked, first, &wrapped);

      // A walk from the first page to the last has ended. Another to find what is not in use has to
      // wait until the pages have had time to be used.
      if (wrapped) {
        endWalk(now);
        if (take != Take::kAny) {
          compressCursor_ = 0;
          break;
        }
      }

      if (!found) {
        break;
      }

      count = std::min(kCompressRun, size_ / kPageSize - first);
      if (take != Take::kAny) {
        // Past what was looked up only if every page there has gone since. None is taken, and those
        // from here on are looked up next.
        count = (first < knownTo) ? std::min(count, knownTo - first) : 0;
      }

      for (size_t i = 0; (i < count) && ((take == Take::kNone) || (marked < wanted - freed)); ++i) {
        auto slot = slots_.get(first + i);
        if (!present(slot)) {
          continue;
        }

        // A page that did not compress last time most likely still does not.
        if ((slot & kIncompressible) && !retry) {
          continue;
        }

        if ((take == Take::kNone) ||
            ((take == Take::kUnused) && ((used >> (first + i - knownFrom)) & 1))) {
          ++walkLeft_;
          continue;
        }

        // Mark the slot before reading the page, so the frame cannot be reused. The frame stays in
        // the slot since it still holds the page.
        frames[i] = frameOf(slot);
        writeSlot(first + i, frames[i] | kCompressing);
        ++marked;
      }

      // advance() counted and passed the first page; the rest of the run is examined too.
      compressCursor_ = first + count;
      looked += count - 1;
    }

    if (!marked) {
      continue;
    }

    // Unmap the run everywhere before reading it, so that from here on every access faults into
    // produce(), which writes the frame back and so cancels the compression. A write to a present,
    // writable page does not fault, so a page left mapped could be stored torn. A page left mapped
    // read-only is no better: once the slot holds a handle, a write fault restores the page into a
    // new frame, and every mapping still showing the old one would read it stale, or lose stores
    // made through it, until the frame was unmapped and freed.
    revokeRun(first * kPageSize, frames, count);

    CompressedHandle handles[kCompressRun] = {};
    bool refused[kCompressRun] = {};
    {
      KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "compress");
      for (size_t i = 0; i < count; ++i) {
        if (frames[i]) {
          handles[i] = compressPage(physicalAddressToVirtual(frames[i]), &refused[i]);
        }
      }
    }

    {
      Spinlock::Region lock(pagesLock_);

      for (size_t i = 0; i < count; ++i) {
        if (!frames[i]) {
          continue;
        }

        if (slots_.get(first + i) != (frames[i] | kCompressing)) {
          // Cancelled: the page was touched while being compressed, so the output is stale and the
          // slot holds the frame again.
          if (handles[i]) {
            releaseCompressedPage(handles[i]);
          }

          frames[i] = 0;
          continue;
        }

        if (!handles[i]) {
          // The page did not compress well enough, or the store could not grow. Restore the slot,
          // marked if the page did not compress; the next access maps it again, and a later sweep
          // will try again.
          writeSlot(first + i, frames[i] | (refused[i] ? kIncompressible : 0));
          frames[i] = 0;
          continue;
        }

        writeSlot(first + i, (handles[i] << kHandleShift) | kCompressed);
      }
    }

    // Nothing maps these frames: revokeRun removed every mapping, and a fault since then would
    // have cancelled the compression rather than mapped the frame again.
    for (size_t i = 0; i < count; ++i) {
      if (frames[i]) {
        freePage(frames[i]);
        ++freed;
        ++walkTaken_;
      }
    }
  }

  return freed;
}

void Pageset::endWalk(uint64_t now) {
  // A walk that took nothing and passed nothing in use found every page compressed, not compressing
  // or not present.
  spentSince_ = (walkTaken_ || walkLeft_ || !walkStarted_) ? 0 : walkStarted_;
  spentChanges_ = changes_.load(std::memory_order_relaxed);
  walkBefore_ = walkStarted_;
  walkStarted_ = now;
  walkEnded_ = now;
  walkTaken_ = 0;
  walkLeft_ = 0;
  ++walks_;
}

bool Pageset::spent(uint64_t ran) const {
  return spentSince_ && (ran + AddressSpace::kRanStep <= spentSince_) &&
         (changes_.load(std::memory_order_relaxed) == spentChanges_);
}

void Pageset::sweepOrder(std::span<const physaddr_t> loaded, uint64_t now, unsigned &rank,
                         uint64_t &ran) {
  rank = bandRank(ProcessBand::kNone);
  ran = 0;

  bool mapped = false;
  Spinlock::Region lock(mappingsLock_);
  for (auto &mapping : mappings_) {
    // The reservation and its address space are alive while the entry is listed: ~Vmar takes its
    // entries off before its members go.
    auto &space = mapping.vmar->space();
    auto spaceRank = bandRank(space.band());
    rank = mapped ? std::max(rank, spaceRank) : spaceRank;
    mapped = true;

    auto spaceRan = space.isGuest() ? space.guestEntered() : space.lastRan();
    if (std::ranges::find(loaded, space.root()) != loaded.end()) {
      spaceRan = now;
    }
    ran = std::max(ran, spaceRan);
  }
}

bool Pageset::mappedSince(uint64_t now, uint64_t within) {
  Spinlock::Region lock(mappingsLock_);
  return !mappings_.empty() || (unmapped_ && (unmapped_ + within > now));
}

bool Pageset::advance(size_t &cursor, size_t &looked, size_t &index, bool *wrapped) const {
  auto pages = size_ / kPageSize;
  while (looked < pages) {
    if (cursor >= pages) {
      cursor = 0;
      if (wrapped) {
        *wrapped = true;
      }
    }

    auto next = slots_.nextStored(cursor, pages);
    if (next == pages) {
      looked += pages - cursor;
      cursor = 0;
      if (wrapped) {
        *wrapped = true;
      }
      continue;
    }

    looked += next - cursor + 1;
    index = next;
    cursor = next + 1;
    return true;
  }

  // A pass that began at the first page has ended at the last one.
  if (cursor >= pages) {
    cursor = 0;
    if (wrapped) {
      *wrapped = true;
    }
  }

  return false;
}

// All slot writes go through here, so the file cache size, the dirty pages and the charge are
// counted in one place. Called with pagesLock_ held.
//
// The cache counts reclaimable pages that are present. The charge counts frames, including one
// being compressed (it still holds its frame), and compressed blocks. A slot leaving the compressed
// state is written before its block is released, so the block's size can still be read here.
void Pageset::writeSlot(size_t index, physaddr_t value) {
  auto previous = slots_.get(index);

  if (reclaimable()) {
    auto was = present(previous);
    if (was != present(value)) {
      if (was) {
        CachedPages.fetch_sub(1, std::memory_order_relaxed);
        cached_.fetch_sub(1, std::memory_order_relaxed);
      } else {
        CachedPages.fetch_add(1, std::memory_order_relaxed);
        cached_.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }

  auto dirtied = false;
  if (tracksWrites()) {
    auto dirty = [](physaddr_t slot) { return present(slot) && (slot & kDirty); };
    dirtied = dirty(value) && !dirty(previous);
    if (dirtied) {
      dirtied = !((DirtyPages.fetch_add(1, std::memory_order_relaxed) + 1) % kDirtyLook);
    } else if (dirty(previous) && !dirty(value)) {
      DirtyPages.fetch_sub(1, std::memory_order_relaxed);
    }
  }

  if (chargeable()) {
    auto frames = [](physaddr_t slot) -> int64_t {
      return (present(slot) || (tagOf(slot) == kCompressing)) ? 1 : 0;
    };

    auto block = [](physaddr_t slot) -> int64_t {
      return (tagOf(slot) == kCompressed)
                 ? static_cast<int64_t>(compressedBlockBytes(slot >> kHandleShift))
                 : 0;
    };

    auto compressed = static_cast<int64_t>(tagOf(value) == kCompressed) -
                      static_cast<int64_t>(tagOf(previous) == kCompressed);
    auto pages = frames(value) - frames(previous);
    if (pages || compressed) {
      countCharge(pages, compressed, block(value) - block(previous));
    }
  }

  // A page made present is one the compression sweep has not seen, unless compressing it failed
  // and this puts it back.
  if (present(value) &&
      !((tagOf(previous) == kCompressing) && (frameOf(previous) == frameOf(value)))) {
    changes_.fetch_add(1, std::memory_order_relaxed);
  }

  slots_.set(index, value);

  // Pages dirtied leave the memory counted as available without the free count changing, so no
  // allocation tells the sweep.
  if (dirtied) {
    wakeReclaimIfShort();
  }
}

void Pageset::countCharge(int64_t pages, int64_t compressed, int64_t bytes) {
  chargedPages_ += static_cast<uint64_t>(pages);
  chargedCompressed_ += static_cast<uint64_t>(compressed);
  chargedCompressedBytes_ += static_cast<uint64_t>(bytes);
  MemoryAccount::count(payer_.get(), pages, compressed, bytes);
}

bool Pageset::charge(MemoryAccount &account) {
  if (!chargeable()) {
    return false;
  }

  MemoryAccountRef previous;
  Spinlock::Region lock(ChargeLock);
  if (payer_ || !account.open_) {
    return false;
  }

  previous = moveChargeLocked(&account);
  return true;
}

Pageset::TransferResult Pageset::transfer(const MemoryAccount &from, MemoryAccount &to) {
  if (!chargeable()) {
    return TransferResult::kNotChargeable;
  }

  MemoryAccountRef previous;
  MemoryAccountRef replaced;
  Spinlock::Region lock(ChargeLock);
  if (payer_.get() != &from) {
    return TransferResult::kNotPayer;
  }

  if (!to.open_) {
    return TransferResult::kClosed;
  }

  previous = moveChargeLocked(&to);
  replaced = std::move(lender_);
  lender_ = previous;
  return TransferResult::kMoved;
}

MemoryAccountRef Pageset::moveChargeLocked(MemoryAccount *to) {
  MemoryAccountRef previous;
  {
    // Under the page lock, so no slot changes between taking the totals from one account and giving
    // them to the other.
    Spinlock::Region lock(pagesLock_);
    auto pages = static_cast<int64_t>(chargedPages_);
    auto compressed = static_cast<int64_t>(chargedCompressed_);
    auto bytes = static_cast<int64_t>(chargedCompressedBytes_);
    MemoryAccount::count(payer_.get(), -pages, -compressed, -bytes);
    MemoryAccount::count(to, pages, compressed, bytes);

    // The slot table moves with the pages it describes, under the same lock as the nodes come and
    // go (see countTable).
    auto table = static_cast<int64_t>(tablePages_ * kPageSize);
    MemoryAccount::countKernel(payer_.get(), -table);
    MemoryAccount::countKernel(to, table);

    previous = std::move(payer_);
    payer_ = to;
  }

  // So does the object, so a process paying for a pageset also pays for what describes it. An
  // unattributed pageset's are charged to nobody.
  kernelCharge().moveTo(to);

  // Not on a list if unattributed, or if a closing account has already taken it off.
  if (ChargeHook::is_linked()) {
    previous->pagesets_.erase(previous->pagesets_.iterator_to(*this));
  }

  if (to) {
    to->pagesets_.push_back(*this);
  }

  return previous;
}

MemoryAccount *Pageset::oldestMapperLocked() {
  // Mappings are appended as they are made, so the first open one is the oldest. A reservation
  // keeps its mapping record until it is destroyed, so this can pick an address space that once
  // mapped the pageset and still holds the reservation.
  Spinlock::Region lock(mappingsLock_);
  for (auto &mapping : mappings_) {
    auto *account = mapping.vmar->space().account();
    if (account && account->open_) {
      return account;
    }
  }

  return nullptr;
}

physaddr_t Pageset::takePage(size_t offset) {
  if ((offset % kPageSize) || (offset >= size_) || pinned()) {
    return 0;
  }

  Spinlock::Region lock(pagesLock_);
  auto index = offset / kPageSize;

  // Expand a compressed page rather than reporting it missing: the caller already confirmed through
  // fault() that the page exists, and a sweep in between would otherwise make it look absent.
  restore(index);

  auto slot = slots_.get(index);
  if (!present(slot)) {
    return 0;
  }

  auto frame = frameOf(slot);

  // Claimed and empty: a zero page next time for a zero source, or another pager request.
  writeSlot(index, kAllocated);
  return frame;
}

void Pageset::supply(size_t offset, Pageset &from, size_t fromOffset, size_t size) {
  KERNEL_TRACE_SCOPE(TraceCategory::kPager, "supply");

  if (!pager_) {
    throw InvalidOperationException();
  }

  // Supplying from itself would take this lock twice.
  if ((&from == this) || (from.source_ != Source::kZero) || from.pinned_) {
    throw InvalidParameterException();
  }

  auto [first, count] = pageRange(offset, size);
  from.pageRange(fromOffset, size);

  // Pages already present are skipped and their source pages left alone. A fault, File.allocate or
  // another supply got there first, which a prefetch or read-ahead running alongside faults
  // expects. Refusing the whole range instead had the pager supply it again a page
  // at a time, each present page refused in turn.
  std::vector<bool> wanted(count, false);
  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    slots_.visit(first, count, [&](size_t index, size_t pages, physaddr_t slot) {
      if (!present(slot)) {
        for (size_t i = 0; i < pages; ++i) {
          wanted[index - first + i] = true;
        }
      }
      return true;
    });
  }

  // Frames are moved, not copied. Each is taken from the source before being unmapped from the
  // source's mappings: revoking first would let a fault map it back in, and once taken no entry can
  // reach it until it is installed below. They are unmapped together once all are taken, so each
  // mapping is invalidated once for the run rather than once a page, which on x86-64 is a round of
  // interrupts to every processor using that address space, the block driver's that lent the
  // buffer among them.
  std::vector<physaddr_t> arrived(count, 0);
  FinishedRequests finished;

  try {
    for (size_t i = 0; i < count; ++i) {
      if (!wanted[i]) {
        continue;
      }

      auto at = fromOffset + i * kPageSize;

      // An unproduced source page is produced now, so supplying from an untouched buffer supplies
      // zeroes.
      auto page = from.fault(at, false, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        throw NotFoundException();
      }

      arrived[i] = from.takePage(at);
      if (!arrived[i]) {
        throw NotFoundException();
      }
    }

    from.revokeRun(fromOffset, arrived.data(), count);

    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    // Every slot taken for gets an entry before any is written, so running out of memory here
    // supplies nothing rather than part of the range.
    for (size_t i = 0; i < count;) {
      if (!arrived[i]) {
        ++i;
        continue;
      }

      auto run = size_t{1};
      while ((i + run < count) && arrived[i + run]) {
        ++run;
      }

      reserveSlots(first + i, run);
      i += run;
    }

    // A page that arrived since it was looked at stays, and the frame for it is freed below.
    for (size_t i = 0; i < count; ++i) {
      if (arrived[i] && !present(slots_.get(first + i))) {
        // Counted only where laps can lower the count again.
        auto again = recordsAccesses() && takeDropped(*this, first + i);
        auto uses = again ? kKeptUses << kUsesShift : 0;
        settle(first + i, arrived[i] | uses, PagerCommand::kRead, finished);
        arrived[i] = 0;
      }
    }
  } catch (...) {
    for (auto physical : arrived) {
      if (physical) {
        freePage(physical);
      }
    }

    throw;
  }

  for (auto physical : arrived) {
    if (physical) {
      freePage(physical);
    }
  }

  // Outside the lock, since finishing wakes threads and must not happen under the fault path's
  // innermost lock.
  finish(finished);
}

void Pageset::answerMissing(size_t offset, size_t size, SystemCallError error) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  auto end = first + count;
  FinishedRequests finished;

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    // Requested pages are stored, so a long range costs what the table holds of it.
    for (auto index = slots_.nextStored(first, end); index < end;
         index = slots_.nextStored(index + 1, end)) {
      if (tagOf(slots_.get(index)) == kPending) {
        settle(index, kAllocated, PagerCommand::kRead, finished, error);
      }
    }
  }

  finish(finished);
}

void Pageset::fail(size_t offset, size_t size, SystemCallError error) {
  assert(error != SystemCallError::kSuccess);
  answerMissing(offset, size, error);
}

void Pageset::releaseRequested(size_t offset, size_t size) {
  answerMissing(offset, size, SystemCallError::kSuccess);
}

void Pageset::allowWrites(size_t offset, size_t size) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  auto end = first + count;
  FinishedRequests finished;

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    for (auto index = slots_.nextStored(first, end); index < end;
         index = slots_.nextStored(index + 1, end)) {
      auto slot = slots_.get(index);

      // The page was dropped between the request and the answer. It will come back through the
      // pager and its first write will ask again; granting the empty slot would grant whatever
      // arrives next.
      if (!present(slot)) {
        continue;
      }

      settle(index, (slot & ~kWriting) | kBacked, PagerCommand::kWrite, finished);
    }
  }

  // Outside the lock, since finishing wakes threads and must not happen under the fault path's
  // innermost lock.
  finish(finished);
}

void Pageset::refuseWrites(size_t offset, size_t size, SystemCallError error) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  auto end = first + count;
  FinishedRequests finished;

  {
    Spinlock::Region lock(pagesLock_);
    for (auto index = slots_.nextStored(first, end); index < end;
         index = slots_.nextStored(index + 1, end)) {
      auto slot = slots_.get(index);
      if (!present(slot)) {
        continue;
      }

      // Restore the slot exactly. The refusal is recorded on the request, not the page, since the
      // volume may have space later.
      settle(index, slot & ~kWriting, PagerCommand::kWrite, finished, error);
    }
  }

  finish(finished);
}

void Pageset::revokeWrites(size_t offset, size_t size) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  auto end = first + count;

  Spinlock::Region lock(pagesLock_);
  for (auto index = slots_.nextStored(first, end); index < end;
       index = slots_.nextStored(index + 1, end)) {
    auto slot = slots_.get(index);
    if (present(slot) && ((slot & (kBacked | kDirty | kWriting)) == kBacked)) {
      writeSlot(index, slot & ~kBacked);
    }
  }
}

void Pageset::collect(size_t offset, Pageset &into, size_t intoOffset, size_t size,
                      uint64_t &dirty) {
  dirty = 0;
  if (!pager_) {
    throw InvalidOperationException();
  }

  // Collecting into itself would take this lock twice.
  if (&into == this) {
    throw InvalidParameterException();
  }

  auto [first, count] = pageRange(offset, size);
  into.pageRange(intoOffset, size);

  // Limited by the one-bit-per-page result; callers with more ask again.
  if (count > kCollectRun) {
    throw OutOfBoundsException();
  }

  auto isDirty = [](physaddr_t slot) { return present(slot) && ((slot & kDirty) != 0); };

  // The target's page, produced if this is the first touch or it was compressed, which allocates.
  auto target = [&](size_t i) {
    auto page = faultReclaiming(into, intoOffset + i * kPageSize, false, false);
    if (page.kind != PagesetFault::Kind::kReady) {
      throw NotFoundException();
    }
    return page.physical;
  };

  for (size_t i = 0; i < count; ++i) {
    physaddr_t frame = 0;
    {
      Spinlock::Region lock(pagesLock_);
      if (!isDirty(slots_.get(first + i))) {
        continue;
      }
    }

    auto copy = target(i);

    {
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_.get(first + i);
      if (!isDirty(slot)) {
        continue;
      }

      // Take the grant back, write-protect, copy, then mark clean; this order means no waiting is
      // needed. A write before the protection is caught by the copy; a write after it faults and
      // asks the pager again. The page stays dirty until it is copied, since reclaim may drop a
      // clean one and its frame may then hold something else.
      frame = frameOf(slot);
      writeSlot(first + i, slot & ~kBacked);
    }

    writeProtect((first + i) * kPageSize, frame);

    // Through the direct map, so filling the target cannot fault on it, and under its lock once its
    // page is seen to be still there, since the target may be compressed meanwhile.
    for (auto index = intoOffset / kPageSize + i;;) {
      {
        Spinlock::Region lock(into.pagesLock_);
        auto slot = into.slots_.get(index);
        if ((into.source_ == Source::kFixed) || (present(slot) && (frameOf(slot) == copy))) {
          memcpy(physicalAddressToVirtual(copy), physicalAddressToVirtual(frame), kPageSize);
          break;
        }
      }

      try {
        copy = target(i);
      } catch (...) {
        // Granted again, as it was, and still dirty.
        {
          Spinlock::Region lock(pagesLock_);
          auto slot = slots_.get(first + i);
          if (present(slot) && (frameOf(slot) == frame)) {
            writeSlot(first + i, slot | kBacked);
          }
        }
        throw;
      }
    }

    // Unless the pager has granted it again meanwhile, when it may have been written since.
    {
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_.get(first + i);
      if (present(slot) && (frameOf(slot) == frame) && !(slot & kBacked)) {
        writeSlot(first + i, slot & ~kDirty);
      }
    }
    dirty |= uint64_t{1} << i;
  }
}

void Pageset::presence(size_t offset, size_t size, uint64_t *bits) {
  if (source_ == Source::kFixed) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  if (count > kPresenceRun) {
    throw OutOfBoundsException();
  }
  memset(bits, 0, (count + 63) / 64 * sizeof(uint64_t));

  Spinlock::Region lock(pagesLock_);
  slots_.visit(first, count, [&](size_t index, size_t pages, physaddr_t slot) {
    auto tag = tagOf(slot);
    if (present(slot) || (tag == kCompressed) || (tag == kCompressing)) {
      for (auto i = index - first; i < index - first + pages; ++i) {
        bits[i / 64] |= uint64_t{1} << (i % 64);
      }
    }
    return true;
  });
}

void Pageset::discard(size_t offset, size_t size) {
  if (pinned()) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  auto end = first + count;

  // One page at a time, in the same order as reclaim: empty the slot before unmapping, so a fault
  // in between gets a new page (from the pager, or zeroed), which the revoke will not match. Only
  // stored slots can hold a page, so a sparse range costs what it holds.
  for (auto index = first;; ++index) {
    physaddr_t frame = 0;

    {
      Spinlock::Region lock(pagesLock_);
      index = slots_.nextStored(index, end);
      if (index == end) {
        break;
      }

      auto slot = slots_.get(index);

      // A page being compressed still holds its frame. Writing the frame back cancels the
      // compression, as restore() does, and the page is then discarded like any other.
      if (tagOf(slot) == kCompressing) {
        slot = frameOf(slot);
        writeSlot(index, slot);
      }

      // A compressed page has no frame to unmap, only its block to give back.
      if (tagOf(slot) == kCompressed) {
        writeSlot(index, kAllocated);
        releaseCompressedPage(slot >> kHandleShift);
        continue;
      }

      // Leave pages with an outstanding write alone. The writer is about to be granted permission,
      // and removing the page would answer for a page that no longer exists.
      if (!present(slot) || (slot & kWriting)) {
        continue;
      }

      frame = frameOf(slot);
      writeSlot(index, kAllocated);
    }

    revoke(index * kPageSize, frame);
    freePage(frame);
  }
}

void Pageset::resize(size_t size) {
  auto rounded = roundSize(size);

  if (pinned()) {
    throw InvalidOperationException();
  }

  // Refuse to shrink. Mappings keep their spans, so removed pages would fault kAbsent inside a
  // window the caller was given. A shorter file is expressed as a smaller length from the service,
  // not by dropping cache pages.
  if (rounded < size_) {
    throw InvalidParameterException();
  }

  if (rounded == size_) {
    return;
  }

  Spinlock::Region lock(pagesLock_);
  if (detached_) {
    throw InvalidOperationException();
  }

  if (rounded < size_) {
    throw InvalidParameterException();
  }

  // Slots past the end already hold what a new slot starts as (claimed and empty for a pager
  // pageset, unclaimed for a zero one), so only a table too short for the new size changes, by a
  // node per level it gains. Those are charged without checking the limit: a file that grew is not
  // refused for it.
  slots_.grow(rounded / kPageSize);
  size_ = rounded;
}

void Pageset::settle(size_t index, physaddr_t slot, PagerCommand command,
                     FinishedRequests &finished, SystemCallError error) {
  auto waited = awaiting(slots_.get(index), command);
  writeSlot(index, slot);
  if (!waited) {
    return;
  }

  // Retire each request covering the page once no page it covers is still waiting, keeping the
  // outstanding list's reference for the caller, which wakes the waiters outside the lock.
  auto at = index * kPageSize;
  for (auto request = outstanding_.begin(); request != outstanding_.end();) {
    auto &each = *request++;
    if ((each.command() != command) || !each.covers(at)) {
      continue;
    }

    if (error != SystemCallError::kSuccess) {
      each.refuse(at, error);
    }
    if (!stillPending(each)) {
      outstanding_.erase(outstanding_.iterator_to(each));
      finished.push_back(each);
    }
  }
}

bool Pageset::stillPending(const PagerRequest &request) const {
  auto first = request.offset() / kPageSize;
  auto count = request.length() / kPageSize;

  for (size_t i = 0; i < count; ++i) {
    if (awaiting(slots_.get(first + i), request.command())) {
      return true;
    }
  }

  return false;
}

bool Pageset::setVolatile(bool wanted) {
  // Only zero-filled memory. Pager pages are already reclaimable, and fixed pages are not the
  // kernel's.
  if ((source_ != Source::kZero) || pinned_) {
    throw InvalidOperationException();
  }

  bool retained;
  {
    Spinlock::Region lock(pagesLock_);
    retained = !purged_;
    if (volatile_ == wanted) {
      return retained;
    }

    // Count the present pages, which join or leave the memory the system counts as available.
    // Computed on each change rather than tracked, to avoid a second count on the fault path.
    uint64_t held = 0;
    slots_.visit(0, size_ / kPageSize, [&held](size_t, size_t, physaddr_t slot) {
      held += present(slot) ? 1 : 0;
      return true;
    });

    volatile_ = wanted;
    if (wanted) {
      // A new offer: purges under a previous offer no longer matter.
      purged_ = false;
      retained = true;
      CachedPages.fetch_add(held, std::memory_order_relaxed);
      cached_.store(held, std::memory_order_relaxed);
    } else {
      CachedPages.fetch_sub(held, std::memory_order_relaxed);
      cached_.store(0, std::memory_order_relaxed);
    }
  }

  // Outside the lock, since the list has its own lock and the two are never held together. The gap
  // between the flag and the list is harmless: reclaimSome checks the flag, so a non-volatile
  // pageset still on the list is skipped, and a volatile one not yet listed is just not swept yet.
  if (wanted) {
    reclaimableAdd(*this, true);
    return retained;
  }

  reclaimableRemove(*this);

  // The withdrawn pages leave the memory counted as available without the free count changing, so
  // no allocation has told the sweep, which may be waiting for one.
  wakeReclaimIfShort();

  // A sweep may have emptied a slot before the offer was withdrawn and not yet unmapped the page,
  // which the program can still write through the old mapping. Such a write would be lost when the
  // unmap lands, so the memory is not the program's again until every such unmap has. No new one
  // can start, since reclaimSome checks the flag under the lock. Polled rather than waited on: only
  // a withdrawal racing a sweep gets here with one outstanding, and it waits for one unmap.
  constexpr uint64_t kRevokePoll = 100;
  for (;;) {
    {
      Spinlock::Region lock(pagesLock_);
      if (!revoking_) {
        break;
      }
    }

    sleep(kRevokePoll);
  }

  return retained;
}

bool Pageset::detach(bool complete) {
  // Returns false instead of throwing because the destructor calls this. Callers that could pass a
  // pageset without a pager never reach here: pagerDetachPageset has already checked that this
  // pager created it.
  if (!pager_) {
    return false;
  }

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      return false;
    }

    detached_ = true;
  }

  // Only requested pages need answering: produce() fails a claimed page of a detached pageset that
  // never arrived. Those are stored, so this walks what the table holds rather than the whole size.
  //
  // One page at a time, to avoid allocating in Pager::~Pager, since shutdown must not fail halfway
  // when the kernel is out of memory.
  for (size_t index = 0;; ++index) {
    FinishedRequests finished;
    {
      Spinlock::Region lock(pagesLock_);
      auto end = size_ / kPageSize;
      index = slots_.nextStored(index, end);
      if (index == end) {
        break;
      }

      auto slot = slots_.get(index);
      if (tagOf(slot) == kPending) {
        settle(index, kAllocated, PagerCommand::kRead, finished, SystemCallError::kCanceled);
      } else if (present(slot) && (slot & kWriting)) {
        // The page stays readable. Only the outstanding write request is cancelled, along with its
        // waiter.
        settle(index, slot & ~kWriting, PagerCommand::kWrite, finished, SystemCallError::kCanceled);
      }
    }

    finish(finished);
  }

  if (complete && pager_->active()) {
    completion_->announce();
  } else {
    completion_->finish();
  }

  return true;
}
} // namespace desktop::kernel
