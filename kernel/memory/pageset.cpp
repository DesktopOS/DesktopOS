/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <cstring>
#include <kernel/compress.h>
#include <kernel/pager.h>
#include <kernel/pageset.h>
#include <kernel/port.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <limits>
#include <utility>

namespace desktop::kernel {
namespace {

// Every pageset a pager fills, which is every page in the system that can be given back.
//
// A global list rather than a walk of the pagers, because what reclaim wants is pages and a pager
// is one level away from them. Its own lock, taken by nothing that holds any other: the sweep
// copies this list and lets go of it before it reaches anything.
// An empty intrusive list, which allocates nothing and cannot throw. The analyser cannot see that
// through boost's constructor and would rather this were constinit, which the list is not.
//
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
boost::intrusive::list<Pageset, boost::intrusive::base_hook<ReclaimHook>> Reclaimable;

// How many pages the pagesets on that list are holding, which is the size of the file cache.
//
// An upper bound on what a sweep could actually recover rather than the exact figure: a page a
// write has dirtied stays until the pager collects it, and this does not tell those apart. Counting
// them separately would mean following the dirty bit through every place it is set and cleared, for
// a number that is only ever a little too high and only while a write is outstanding.
std::atomic<uint64_t> CachedPages;
size_t ReclaimableCount = 0;
Spinlock ReclaimLock;

// And every pageset the kernel fills with zeroes, which is every page in the system that can be
// compressed. Separate from the list above because the two are different rungs of the same ladder
// and a sweep walks them in order, not because the pagesets are different kinds of thing.
//
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
boost::intrusive::list<Pageset, boost::intrusive::base_hook<CompressHook>> Compressible;
size_t CompressibleCount = 0;
Spinlock CompressLock;
} // namespace

// Where a pageset joins the list decides what a sweep spends first.
//
// Memory a program offered goes to the front and the file cache behind it, so what was offered is
// what goes first. Two reasons, and the second is the stronger. A program that made memory volatile
// said to take it; nobody said that about the file cache, which the kernel filled on its own
// initiative for programs that only read files. And a file page is not as cheap to drop as it
// looks: under real pressure it is fetched again by a pager that is itself short of memory, and a
// page of a running program's code taken at the wrong moment cannot be brought back at all.
//
// A sweep moves what it took to the back, so this decides the order once rather than for ever.
void reclaimableAdd(Pageset &pageset, bool first) {
  Spinlock::Region lock(ReclaimLock);
  if (first) {
    Reclaimable.push_front(pageset);
  } else {
    Reclaimable.push_back(pageset);
  }

  ++ReclaimableCount;
}

// Moves one to the back, so that the next sweep begins with something else.
//
// Without this a sweep always started at the front and stopped as soon as it had what it asked for,
// so the pagesets at the head were stripped over and over while those behind them kept everything.
// Pageset::reclaimSome already carries a cursor for the same reason one page down; this is that
// idea one level up, over the list rather than over the slots.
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

size_t reclaimableCopy(std::vector<PagesetRef> &into) {
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(ReclaimLock);
      wanted = ReclaimableCount;
      if (into.capacity() >= wanted) {
        for (auto &pageset : Reclaimable) {
          into.emplace_back(&pageset);
        }

        return into.size();
      }
    }

    into.reserve(wanted + 4);
  }
}

// The same three for the compress list. A pageset joins it when it is created and leaves when it
// is destroyed, and nothing moves it in between: whether a sweep may compress it is a question
// compressSome answers from the pageset itself, so a pageset that has been offered stays here and
// simply refuses.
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
          into.emplace_back(&pageset);
        }

        return into.size();
      }
    }

    into.reserve(wanted + 4);
  }
}

Pageset::Pageset(Source source, Ownership ownership, size_t size, bool directMapped,
                 physaddr_t base, std::vector<physaddr_t> slots, std::shared_ptr<PagerState> pager,
                 uintptr_t key, PagerRequestRef completion)
    : size_(size), source_(source), ownership_(ownership), directMapped_(directMapped), base_(base),
      slots_(std::move(slots)), pager_(std::move(pager)), key_(key),
      completion_(std::move(completion)) {}

// Nothing is locked here. This runs when the last reference is gone, and a mapping holds one for as
// long as it exists, so there is neither a fault to race with nor a page table still translating
// through any of these.
Pageset::~Pageset() {
  reclaimableRemove(*this);
  compressibleRemove(*this);

  if (pager_ && PagerPagesetHook::is_linked()) {
    detach(published_);
    pager_->remove(*this);
  }

  // Whatever is still outstanding was finished by the detach above; this is only the references the
  // list itself holds.
  while (!outstanding_.empty()) {
    auto &request = outstanding_.front();
    outstanding_.pop_front();
    intrusive_ptr_release(&request);
  }

  switch (ownership_) {
  case Ownership::kNothing:
    break;

  case Ownership::kPages: {
    uint64_t held = 0;
    for (auto slot : slots_) {
      if (present(slot)) {
        freePage(frameOf(slot));
        ++held;
        continue;
      }

      // A page being compressed still owns its frame -- the compressor took the right to write to
      // it away and is reading it, and nothing has been stored yet. One that has been compressed
      // owns a block instead. Both are this pageset's and both go with it.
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
    }

    // Counted in one go rather than through writeSlot, because the table is about to go with the
    // object and there is nothing left for a slot to say.
    if (reclaimable()) {
      CachedPages.fetch_sub(held, std::memory_order_relaxed);
    }
    break;
  }

  case Ownership::kBlock:
    // One call for the whole block, whatever its order: the size was written where the address
    // points when the block was handed out, so the allocator does not have to be told it again.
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

physaddr_t Pageset::failedSlot(SystemCallError error) {
  auto value = static_cast<physaddr_t>(error);
  if (value >= kErrorLimit) {
    // Nothing pagerFailPages accepts is this large, and a failure the slot cannot carry is better
    // reported as one it can than silently truncated into a different error.
    value = static_cast<physaddr_t>(SystemCallError::kUnexpected);
  }

  return kFailed | (value << kErrorShift);
}

SystemCallError Pageset::errorOf(physaddr_t slot) {
  return static_cast<SystemCallError>((slot >> kErrorShift) & (kErrorLimit - 1));
}

PagesetRef Pageset::createAnonymous(size_t size) {
  auto rounded = roundSize(size);
  if (rounded > kMaxSize) {
    throw InvalidParameterException();
  }

  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<physaddr_t> slots(rounded / kPageSize, kUnallocated);

  auto created = (new Pageset(Source::kZero, Ownership::kPages, rounded, true, 0, std::move(slots),
                              nullptr, 0, nullptr))
                     ->makeShared<Pageset>();

  // On the compress list for the whole of its life. It has nothing in it yet, which costs a sweep
  // one look at an empty table -- cheaper than deciding when a pageset becomes worth watching.
  compressibleAdd(*created);
  return created;
}

PagesetRef Pageset::createPhysical(physaddr_t address, size_t size) {
  if (address % kPageSize) {
    throw InvalidParameterException();
  }

  auto rounded = roundSize(size);

  // A range that runs off the end of the address space is not a range. Written as a subtraction so
  // that the check itself cannot wrap.
  if (rounded > std::numeric_limits<physaddr_t>::max() - address) {
    throw OutOfBoundsException();
  }

  // The first and last page decide it. A range with RAM at either end is treated as reached by the
  // direct map even if the middle is a hole, which refuses more than it has to rather than allowing
  // a second view of a page the kernel is already looking at write-back. Answered once, at
  // creation, rather than on every mapping: the page database is walked to answer it and the answer
  // cannot change.
  auto reached = isPhysicalMemory(address) || isPhysicalMemory(address + rounded - 1);

  return (new Pageset(Source::kFixed, Ownership::kNothing, rounded, reached, address, {}, nullptr,
                      0, nullptr))
      ->makeShared<Pageset>();
}

PagesetRef Pageset::createPhysicalView(physaddr_t address, size_t size, MemoryCache cache) {
  auto created = createPhysical(address, size);
  created->cacheFixed_ = true;
  created->requiredCache_ = cache;
  return created;
}

PagesetRef Pageset::createContiguous(size_t size, physaddr_t limit) {
  auto rounded = roundSize(size);
  auto pages = rounded / kPageSize;

  unsigned order = 0;
  while ((size_t{1} << order) < pages) {
    ++order;
  }

  // The allocator panics rather than throwing on an order it cannot serve, and a request from user
  // mode is not something to bring the machine down over.
  if (order > kMaxAllocationOrder) {
    throw OutOfBoundsException();
  }

  // Zeroed, because these pages have been somewhere and whoever asked for them has no claim on what
  // was in them. The extent is the block's rather than what was asked for -- an order rounds up --
  // so the pageset describes every page it actually holds and none of it is left uncleared.
  auto block = bytesInOrder(order);
  auto address = allocatePages(order, true, limit);

  try {
    return (new Pageset(Source::kFixed, Ownership::kBlock, block, true, address, {}, nullptr, 0,
                        nullptr))
        ->makeShared<Pageset>();
  } catch (...) {
    freePage(address);
    throw;
  }
}

PagesetRef Pageset::createScatter(size_t size, physaddr_t limit,
                                  std::vector<physaddr_t> &addresses) {
  auto rounded = roundSize(size);
  if (rounded > kMaxSize) {
    throw InvalidParameterException();
  }

  // Make the object first. A failure below then releases it normally, and its destructor gives
  // back every page already installed in a slot without a separate partial-allocation path here.
  std::vector<physaddr_t> slots(rounded / kPageSize, kUnallocated);
  auto created = (new Pageset(Source::kZero, Ownership::kPages, rounded, true, 0, std::move(slots),
                              nullptr, 0, nullptr))
                     ->makeShared<Pageset>();

  for (auto &slot : created->slots_) {
    slot = allocatePages(0, true, limit);
  }

  // Logical order is ours to choose. Sorting makes pages that happened to be neighbours appear
  // next to one another in the pageset, which lets a driver describe them as one DMA run without
  // imposing a contiguous-allocation requirement on any of them.
  std::sort(created->slots_.begin(), created->slots_.end());
  addresses = created->slots_;
  return created;
}

PagesetRef Pageset::createPaged(const std::shared_ptr<PagerState> &pager, uintptr_t key,
                                size_t size) {
  auto rounded = roundSize(size);
  if (rounded > kMaxSize) {
    throw InvalidParameterException();
  }

  auto port = pager->port();
  if (!port) {
    throw InvalidOperationException();
  }

  // Every offset of one of these exists from the start. Which page of it is present is a question
  // the pager answers, so there is nothing for allocate() to add and no state in which an offset is
  // both inside the pageset and not part of it.
  std::vector<physaddr_t> slots(rounded / kPageSize, kAllocated);
  auto completion = PagerRequest::create(std::move(port), key, PagerCommand::kComplete, 0, 0);

  auto created = (new Pageset(Source::kPager, Ownership::kPages, rounded, true, 0, std::move(slots),
                              pager, key, std::move(completion)))
                     ->makeShared<Pageset>();

  pager->attach(*created);

  // The only kind whose pages can be given back, so the only kind the sweep has to know about.
  reclaimableAdd(*created, false);
  return created;
}

std::pair<size_t, size_t> Pageset::pageRange(size_t offset, size_t size) const {
  if (!size || (offset % kPageSize) || (size % kPageSize)) {
    throw InvalidParameterException();
  }

  // Arranged so that neither comparison can wrap, which a request larger than the whole pageset
  // would otherwise do.
  if ((offset >= size_) || (size > size_ - offset)) {
    throw OutOfBoundsException();
  }

  return {offset / kPageSize, size / kPageSize};
}

void Pageset::allocate(size_t offset, size_t size) {
  auto [first, count] = pageRange(offset, roundSize(size));

  // Every page of a fixed pageset is there already, so a claim has nothing to say about it.
  if (source_ == Source::kFixed) {
    return;
  }

  // The whole range was found to be inside the pageset before anything is claimed, and claiming a
  // page cannot fail, so there is no half-done state for a caller to be left in.
  Spinlock::Region lock(pagesLock_);
  for (auto slot = first; slot < first + count; ++slot) {
    if (slots_[slot] == kUnallocated) {
      writeSlot(slot, kAllocated);
    }
  }
}

void Pageset::attachMapping(PagesetMapping &mapping) {
  Spinlock::Region lock(mappingsLock_);
  mappings_.push_back(mapping);
  ++mappingCount_;
}

void Pageset::detachMapping(PagesetMapping &mapping) {
  Spinlock::Region lock(mappingsLock_);
  if (mapping.PagesetMappingHook::is_linked()) {
    mappings_.erase(mappings_.iterator_to(mapping));
    --mappingCount_;
  }
}

void Pageset::mappers(std::vector<VmarRef> &into) {
  // Copied out and let go of, because what follows takes an address space's region lock and this
  // lock is taken inside one. Sized outside the lock and filled inside it, there being no
  // allocating under a spinlock -- and retried if the list grew in between, which is the one thing
  // that can make the room too small.
  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(mappingsLock_);
      wanted = mappingCount_;
      if (into.capacity() >= wanted) {
        for (auto &mapping : mappings_) {
          into.emplace_back(mapping.vmar);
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

  // A reference to each was taken above, so none of them can be destroyed while this runs -- which
  // is what makes it safe to have let the list go.
  for (const auto &vmar : walking) {
    vmar->space().revokeIn(*vmar, *this, offset, frame);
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
  for (const auto &request : outstanding_) {
    if ((request.command() == command) && request.covers(at)) {
      return const_cast<PagerRequest *>(&request);
    }
  }

  return nullptr;
}

// A page waiting for its contents and a page waiting for permission to be written are different
// states of different slots, but one run of offsets can be covered by a request of each: a read
// that has answered for some of its pages leaves the rest outstanding while the answered ones are
// already being written to. So which request a slot belongs to is a question about the command as
// well as the offset.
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

void Pageset::retire(PagerRequest &request) {
  outstanding_.erase(outstanding_.iterator_to(request));
  intrusive_ptr_release(&request);
}

PagesetFault Pageset::fault(size_t offset, bool write, bool allowPager) {
  if (revoked()) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // A mapping cannot reach past the end of what it maps, so this is the check that says a bug
  // somewhere else produces no page rather than reading off the end of the pageset.
  if (offset >= size_) {
    return {PagesetFault::Kind::kAbsent};
  }

  auto index = offset / kPageSize;

  // Arithmetic, and every page of it is there. No table, no lock, nothing to produce.
  if (source_ == Source::kFixed) {
    return {PagesetFault::Kind::kReady, base_ + index * kPageSize, nullptr,
            SystemCallError::kSuccess, true};
  }

  if (source_ == Source::kZero) {
    Spinlock::Region lock(pagesLock_);
    return produce(index, false);
  }

  // A page the pager has not been asked about needs a request, and making one allocates -- so the
  // run it will cover is worked out here, the request is made outside the lock, and what it really
  // claims is settled when the lock comes back.
  //
  // Both kinds of miss take this path and they differ only in what they are looking for: a page
  // that is not there, or a page that is there and may not be written to yet.
  auto command = PagerCommand::kRead;
  size_t run = 0;
  {
    Spinlock::Region lock(pagesLock_);
    auto answer = produce(index, write);
    if ((answer.kind != PagesetFault::Kind::kWait) || answer.request || !allowPager) {
      return answer;
    }

    if (present(slots_[index])) {
      command = PagerCommand::kWrite;
      run = unbackedRun(index);
    } else {
      run = missingRun(index);
    }
  }

  auto port = pager_->port();
  if (!port) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // How many pages one request asks for. The interesting number here is the ceiling: a run stops at
  // kFaultRun whatever is missing beyond it, so a file read sequentially costs one round trip per
  // sixty-four kilobytes and there is no readahead past that.
  traceCounter(TraceCategory::kPager, "pagerRun", run);

  auto candidate = PagerRequest::create(std::move(port), key_, command, offset, run * kPageSize);

  Spinlock::Region lock(pagesLock_);
  if (detached_) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // Only the pages nobody has asked about, which may be fewer than the run was: what changed in
  // between is another faulter claiming some of them, and those are already waiting on a request of
  // their own. The request says what it claimed rather than what it hoped for, because what it
  // covers is what decides when it is finished with.
  size_t claimed = 0;
  if (command == PagerCommand::kWrite) {
    while ((claimed < run) && present(slots_[index + claimed]) &&
           !(slots_[index + claimed] & (kBacked | kWriting))) {
      writeSlot(index + claimed, slots_[index + claimed] | kWriting);
      ++claimed;
    }
  } else {
    while ((claimed < run) && (slots_[index + claimed] == kAllocated)) {
      writeSlot(index + claimed, kPending);
      ++claimed;
    }
  }

  if (claimed) {
    candidate->shorten(claimed * kPageSize);
    outstanding_.push_back(*candidate);

    // The list keeps the request alive on its own, because a pending slot is eight bytes and has
    // nowhere to put a reference. Released by retire() or by the destructor.
    intrusive_ptr_add_ref(candidate.get());
  }

  return produce(index, write);
}

void Pageset::revokeAll() {
  if (revoked_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }

  std::vector<VmarRef> walking;
  mappers(walking);
  for (const auto &vmar : walking) {
    vmar->space().revokeAllIn(*vmar, *this);
  }
}

size_t Pageset::missingRun(size_t index) const {
  auto limit = slots_.size() - index;
  if (limit > kFaultRun) {
    limit = kFaultRun;
  }

  size_t run = 0;
  while ((run < limit) && (slots_[index + run] == kAllocated)) {
    ++run;
  }

  return run;
}

size_t Pageset::unbackedRun(size_t index) const {
  auto limit = slots_.size() - index;
  if (limit > kFaultRun) {
    limit = kFaultRun;
  }

  // Present and neither backed nor already asked about. A page that is not there stops the run: it
  // is a read this request has nothing to say about, and the reader that finds it makes its own.
  size_t run = 0;
  while ((run < limit) && present(slots_[index + run]) &&
         !(slots_[index + run] & (kBacked | kWriting))) {
    ++run;
  }

  return run;
}

bool Pageset::restore(size_t index) {
  auto slot = slots_[index];

  if (tagOf(slot) == kCompressing) {
    // The compressor is reading this frame and has not stored anything yet. Writing the frame back
    // is the whole of undoing it: the compressor checks the slot again before it installs a handle,
    // finds it changed, and throws away what it compressed. Nothing waits and nothing is woken.
    writeSlot(index, frameOf(slot));
    return true;
  }

  if (tagOf(slot) != kCompressed) {
    return false;
  }

  // Not zeroed, because expanding writes every byte of it. The page before the slot, so that a
  // shortage leaves the compressed page exactly where it was rather than losing it.
  KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "decompress");

  auto frame = allocatePage(false);
  expandCompressedPage(slot >> kHandleShift, physicalAddressToVirtual(frame));
  writeSlot(index, frame);

  // Last, so that nothing before this can fail with the block already gone.
  releaseCompressedPage(slot >> kHandleShift);
  return true;
}

PagesetFault Pageset::produce(size_t index, bool write) {
  // A page that is here in a form nothing can map. Undone before anything else is asked about the
  // slot, so that every question below is asked of a slot in one of the states it always had.
  //
  // Except a read of a page being compressed, which is left alone: the frame is still there and
  // still holds the page, so a reader can be shown it. What the reader must not be given is the
  // right to write to it, which is what the false below says -- and the write that then faults is
  // what cancels the compression.
  if (!present(slots_[index]) &&
      ((tagOf(slots_[index]) == kCompressed) || (tagOf(slots_[index]) == kCompressing))) {
    if (!write && (tagOf(slots_[index]) == kCompressing)) {
      return {PagesetFault::Kind::kReady, frameOf(slots_[index]), nullptr,
              SystemCallError::kSuccess, false};
    }

    restore(index);
  }

  auto slot = slots_[index];

  if (present(slot)) {
    // A page that is there answers a read whatever else is true of it. A write to one the pager has
    // not been asked about is the second kind of miss: the page stays where it is and the writer
    // waits, so a reader is never held up by a writer's question.
    if (write && tracksWrites() && !(slot & kDirty)) {
      if (slot & kWriting) {
        auto *request = requestFor(index * kPageSize, PagerCommand::kWrite);
        return {PagesetFault::Kind::kWait, 0, PagerRequestRef(request)};
      }

      if (!(slot & kBacked)) {
        // A detached pageset has nobody left to ask where the bytes would go.
        if (detached_) {
          return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
        }

        // Nothing has asked yet, so there is nothing to wait on. fault() is where that turns into a
        // request, and where a caller that may not make one is told no.
        return {PagesetFault::Kind::kWait};
      }

      // Backed and about to be written, which is the moment it stops matching the volume.
      slot |= kDirty;
      writeSlot(index, slot);
    }

    return {PagesetFault::Kind::kReady, frameOf(slot), nullptr, SystemCallError::kSuccess,
            !tracksWrites() || ((slot & kDirty) != 0)};
  }

  switch (tagOf(slot)) {
  case kUnallocated:
    return {PagesetFault::Kind::kAbsent};

  case kAllocated:
    if (source_ == Source::kZero) {
      // Zeroed, because this page has never been anywhere and the process about to see it has no
      // claim on whatever was in it. Under the lock, so that two processors faulting on the same
      // offset agree on which page it is rather than each producing one and one of them leaking.
      writeSlot(index, allocatePage(true));
      return {PagesetFault::Kind::kReady, frameOf(slots_[index]), nullptr,
              SystemCallError::kSuccess, true};
    }

    // A page of a detached pageset that never arrived is one that never will.
    if (detached_) {
      return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
    }

    // Nobody has asked the pager yet, so there is nothing to wait on. fault() is where that turns
    // into a request, and where a caller that may not make one is told no.
    return {PagesetFault::Kind::kWait};

  case kPending: {
    auto *request = requestFor(index * kPageSize, PagerCommand::kRead);
    return {PagesetFault::Kind::kWait, 0, PagerRequestRef(request)};
  }

  case kFailed:
    return {PagesetFault::Kind::kFailed, 0, nullptr, errorOf(slot)};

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

size_t Pageset::reclaimSome(size_t wanted) {
  if (!reclaimable() || !wanted) {
    return 0;
  }

  size_t freed = 0;
  for (size_t looked = 0; (freed < wanted) && (looked < slots_.size()); ++looked) {
    size_t index = 0;
    physaddr_t frame = 0;

    {
      Spinlock::Region lock(pagesLock_);
      index = reclaimCursor_;
      reclaimCursor_ = (reclaimCursor_ + 1) % slots_.size();

      // A detached pageset has nothing left to ask for, so a page taken from it would be one
      // nothing could bring back.
      if (detached_) {
        continue;
      }

      // A page of offered memory that was compressed before it was offered. Its block goes the way
      // its frame would have: this pageset is one a sweep may empty, and a compressed page it may
      // not empty would be memory that had become unreachable by being made cheaper to hold.
      if (tagOf(slots_[index]) == kCompressed) {
        auto handle = slots_[index] >> kHandleShift;
        writeSlot(index, kAllocated);
        purged_ = true;
        releaseCompressedPage(handle);

        // Not counted. What came back is a block and not a frame, and the store gives a page back
        // only when the last block on it goes -- so counting this as a page recovered would tell
        // the sweep it had what it asked for when it may have got nothing.
        continue;
      }

      if (!present(slots_[index])) {
        continue;
      }

      // Nor a page the volume does not hold the bytes of, or one a write is waiting on. Giving back
      // a dirty page would be losing the write, and the kernel has nowhere to send it: writeback is
      // pulled by the pager and never pushed from here, because pushing it would mean allocating a
      // request exactly when the system is short of memory. So the sweep passes over it and the
      // pager's own flush is what makes it collectable again. See services/files.md.
      if (slots_[index] & (kDirty | kWriting)) {
        continue;
      }

      // Claimed and empty again, which for a pager source is a page to ask for once more.
      //
      // Emptied before the entries are taken down rather than after, and that order is what makes
      // this need no waiting at all: a faulter arriving in between asks the pager and is given a
      // page of its own, and the revoke below cannot touch it because it names the frame this took.
      frame = frameOf(slots_[index]);
      writeSlot(index, kAllocated);
      purged_ = true;
    }

    revoke(index * kPageSize, frame);
    freePage(frame);
    ++freed;
  }

  return freed;
}

size_t Pageset::compressSome(size_t wanted) {
  // Memory that has been offered is left to reclaimSome, which drops its pages for nothing. Paying
  // a compression for a page the program said to take would be paying for the wrong thing.
  if (!compressible() || volatile_ || !wanted) {
    return 0;
  }

  size_t freed = 0;
  for (size_t looked = 0; (freed < wanted) && (looked < slots_.size()); ++looked) {
    size_t index = 0;
    physaddr_t frame = 0;

    {
      Spinlock::Region lock(pagesLock_);
      index = compressCursor_;
      compressCursor_ = (compressCursor_ + 1) % slots_.size();

      if (!present(slots_[index])) {
        continue;
      }

      // Claimed before the page is read, so that everything below knows the frame cannot be given
      // to anything else. The frame stays in the slot, because it is still where the page is.
      frame = frameOf(slots_[index]);
      writeSlot(index, frame | kCompressing);
    }

    // The right to write to it, taken away everywhere it is mapped. This is what the whole state
    // exists for: a write to a page that is present and writable does not fault, so a compressor
    // reading the frame without this would be racing a writer on another processor and would store
    // half of each. After it, a write faults, reaches produce(), and cancels this.
    writeProtect(index * kPageSize, frame);

    physaddr_t handle = 0;
    {
      KERNEL_TRACE_SCOPE(TraceCategory::kCompress, "compress");
      handle = compressPage(physicalAddressToVirtual(frame));
    }

    {
      Spinlock::Region lock(pagesLock_);

      if (slots_[index] != (frame | kCompressing)) {
        // Cancelled. Something wrote to the page while it was being read, so what was compressed
        // is a page that no longer exists and the slot holds the frame again.
        if (handle) {
          releaseCompressedPage(handle);
        }

        continue;
      }

      if (!handle) {
        // A page that would not compress small enough to be worth storing, or a store that could
        // not grow. Put back exactly as it was found; the next sweep will pass over it again.
        writeSlot(index, frame);
        continue;
      }

      writeSlot(index, (handle << kHandleShift) | kCompressed);
    }

    // Emptied before the entries come down, which is the order reclaimSome uses and for the same
    // reason: a faulter arriving in between reads the slot, expands the page into a frame of its
    // own, and the walk below cannot touch that one because it names the frame this took.
    revoke(index * kPageSize, frame);
    freePage(frame);
    ++freed;
  }

  return freed;
}

// The one place a slot is written, so that what the file cache holds is counted once rather than at
// each of the several places a page arrives or leaves. Called with pagesLock_ held.
//
// Only a pager's pages are counted, because only they can be given back: a zero-sourced page has
// nowhere to come from a second time, and a fixed pageset's pages were never the kernel's.
void Pageset::writeSlot(size_t index, physaddr_t value) {
  if (reclaimable()) {
    auto was = present(slots_[index]);
    if (was != present(value)) {
      if (was) {
        CachedPages.fetch_sub(1, std::memory_order_relaxed);
      } else {
        CachedPages.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }

  slots_[index] = value;
}

physaddr_t Pageset::takePage(size_t offset) {
  if ((offset % kPageSize) || (offset >= size_) || (source_ == Source::kFixed)) {
    return 0;
  }

  Spinlock::Region lock(pagesLock_);
  auto index = offset / kPageSize;

  // A page held compressed is still a page this pageset has. Produced here rather than reported
  // missing, because the caller established through fault() that there was one and a sweep landing
  // between the two would otherwise read as a page that had never been there.
  restore(index);

  auto slot = slots_[index];
  if (!present(slot)) {
    return 0;
  }

  auto frame = frameOf(slot);

  // Claimed and empty, which for a zero source is a page of zeroes next time and for a pager source
  // is a page to ask for again.
  writeSlot(index, kAllocated);
  return frame;
}

void Pageset::supply(size_t offset, Pageset &from, size_t fromOffset, size_t size) {
  KERNEL_TRACE_SCOPE(TraceCategory::kPager, "supply");

  if (!pager_) {
    throw InvalidOperationException();
  }

  // A pageset supplying itself is not a transfer, and letting it through would take this lock
  // twice.
  if (&from == this) {
    throw InvalidParameterException();
  }

  auto [first, count] = pageRange(offset, size);
  from.pageRange(fromOffset, size);

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    for (size_t i = 0; i < count; ++i) {
      auto slot = slots_[first + i];
      if (present(slot) || (tagOf(slot) == kFailed)) {
        throw AlreadyExistsException();
      }
    }
  }

  // Moved rather than copied. Each frame is taken out of the source first and out of the mappings
  // of it second, and that order is what makes it safe: a frame revoked before it was taken could
  // be faulted straight back in, and one taken before it was revoked is one nothing can reach
  // through an entry that still names it, because it is not this pageset's until the install below.
  std::vector<physaddr_t> arrived(count, 0);
  // Completion storage must exist before settle transfers page ownership.
  std::vector<PagerRequestRef> wake(count);

  try {
    for (size_t i = 0; i < count; ++i) {
      auto at = fromOffset + i * kPageSize;

      // A page the source has not produced yet is produced now, which is what makes supplying out
      // of a buffer nothing wrote to a page of zeroes rather than a failure.
      auto page = from.fault(at, false, false);
      if (page.kind != PagesetFault::Kind::kReady) {
        throw NotFoundException();
      }

      arrived[i] = from.takePage(at);
      if (!arrived[i]) {
        throw NotFoundException();
      }

      from.revoke(at, arrived[i]);
    }

    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    for (size_t i = 0; i < count; ++i) {
      auto slot = slots_[first + i];
      if (present(slot) || (tagOf(slot) == kFailed)) {
        throw AlreadyExistsException();
      }
    }

    for (size_t i = 0; i < count; ++i) {
      wake[i] = settle(first + i, arrived[i], PagerCommand::kRead);
      arrived[i] = 0;
    }
  } catch (...) {
    for (auto physical : arrived) {
      if (physical) {
        freePage(physical);
      }
    }

    throw;
  }

  // Outside the lock, because finishing wakes threads and a wake must not run with the innermost
  // lock of the fault path held.
  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

void Pageset::fail(size_t offset, size_t size, SystemCallError error) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  std::vector<PagerRequestRef> wake(count);

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    for (size_t i = 0; i < count; ++i) {
      auto slot = slots_[first + i];
      if (present(slot) || (tagOf(slot) == kFailed)) {
        throw AlreadyExistsException();
      }
    }

    for (size_t i = 0; i < count; ++i) {
      wake[i] = settle(first + i, failedSlot(error), PagerCommand::kRead);
    }
  }

  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

void Pageset::allowWrites(size_t offset, size_t size) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  std::vector<PagerRequestRef> wake(count);

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }

    for (size_t i = 0; i < count; ++i) {
      auto slot = slots_[first + i];

      // A page that went away between the request and the answer is one this has nothing to say
      // about: it comes back through the pager, and its first write asks again. Granting anything
      // to the slot it left behind would be granting it to whatever arrives next.
      if (!present(slot)) {
        continue;
      }

      wake[i] = settle(first + i, (slot & ~kWriting) | kBacked, PagerCommand::kWrite);
    }
  }

  // Outside the lock, because finishing wakes threads and a wake must not run with the innermost
  // lock of the fault path held.
  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

void Pageset::refuseWrites(size_t offset, size_t size, SystemCallError error) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);
  std::vector<PagerRequestRef> wake(count);

  {
    Spinlock::Region lock(pagesLock_);

    for (size_t i = 0; i < count; ++i) {
      auto slot = slots_[first + i];
      if (!present(slot)) {
        continue;
      }

      // Back to exactly what it was. Nothing is left behind saying this page was refused, because
      // the refusal is the request's and a volume that had nowhere to put these bytes may have
      // somewhere later.
      wake[i] = settle(first + i, slot & ~kWriting, PagerCommand::kWrite);
    }
  }

  for (auto &request : wake) {
    if (request) {
      request->refuse(error);
      request->finish();
    }
  }
}

uint64_t Pageset::collect(size_t offset, Pageset &into, size_t intoOffset, size_t size) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  // A pageset collecting itself is not a transfer, and letting it through would take this lock
  // twice.
  if (&into == this) {
    throw InvalidParameterException();
  }

  auto [first, count] = pageRange(offset, size);
  into.pageRange(intoOffset, size);

  // One bit per page in the answer, which is what bounds this rather than anything about the
  // transfer: a caller that wants more asks again.
  if (count > kCollectRun) {
    throw OutOfBoundsException();
  }

  uint64_t dirty = 0;
  for (size_t i = 0; i < count; ++i) {
    physaddr_t frame = 0;

    {
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_[first + i];
      if (!present(slot) || !(slot & kDirty)) {
        continue;
      }

      // Cleaned first, then taken out of every mapping's reach, then copied -- and that order is
      // the whole of why this needs no waiting. A write that lands before the protection is taken
      // is one the copy below still catches; a write after it faults, asks the pager again, and
      // dirties the page again. The backing goes with the dirt so that what the pager has granted
      // and not yet collected is exactly what may be dirty.
      frame = frameOf(slot);
      writeSlot(first + i, frame);
    }

    writeProtect((first + i) * kPageSize, frame);

    // Through the direct map, so that filling the answer can never fault on the buffer it is
    // filling. The target produces its page if this is the first thing to touch it.
    auto page = into.fault(intoOffset + i * kPageSize, false, false);
    if (page.kind != PagesetFault::Kind::kReady) {
      throw NotFoundException();
    }

    memcpy(physicalAddressToVirtual(page.physical), physicalAddressToVirtual(frame), kPageSize);
    dirty |= uint64_t{1} << i;
  }

  return dirty;
}

void Pageset::discard(size_t offset, size_t size) {
  if (!pager_) {
    throw InvalidOperationException();
  }

  auto [first, count] = pageRange(offset, size);

  // One page at a time, and in the order reclaim uses: the frame leaves the slot before it leaves
  // the tables, so a faulter arriving in between asks the pager and is given a page of its own --
  // which the walk cannot touch, because it names the frame this took.
  for (size_t i = 0; i < count; ++i) {
    physaddr_t frame = 0;

    {
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_[first + i];

      // A page a write is waiting on is left where it is. The writer is about to be told it may
      // proceed, and taking the page out from under it would answer a question about a page that
      // had gone.
      if (!present(slot) || (slot & kWriting)) {
        continue;
      }

      frame = frameOf(slot);
      writeSlot(first + i, kAllocated);
    }

    revoke((first + i) * kPageSize, frame);
    freePage(frame);
  }
}

void Pageset::resize(size_t size) {
  auto rounded = roundSize(size);

  if (source_ == Source::kFixed) {
    throw InvalidOperationException();
  }

  if (rounded > kMaxSize) {
    throw OutOfBoundsException();
  }

  // Refused rather than truncated. A mapping keeps the span it was given, so pages that went would
  // become an address that faults kAbsent inside a window a caller was told it had -- and a file
  // that got shorter is the service reporting a smaller length, not the cache losing its pages.
  if (rounded < size_) {
    throw InvalidParameterException();
  }

  if (rounded == size_) {
    return;
  }

  // Built here and swapped under the lock, because building it allocates and pagesLock_ is the
  // innermost lock a fault takes. What the new slots start as is what a pageset of this kind starts
  // as: claimed and empty for a pager's, unclaimed for the kernel's own.
  std::vector<physaddr_t> grown(rounded / kPageSize,
                                (source_ == Source::kPager) ? kAllocated : kUnallocated);

  Spinlock::Region lock(pagesLock_);
  if (detached_) {
    throw InvalidOperationException();
  }

  if (rounded < size_) {
    throw InvalidParameterException();
  }

  for (size_t i = 0; i < slots_.size(); ++i) {
    grown[i] = slots_[i];
  }

  slots_ = std::move(grown);
  size_ = rounded;
}

PagerRequestRef Pageset::settle(size_t index, physaddr_t slot, PagerCommand command) {
  PagerRequestRef finished;
  auto *request =
      awaiting(slots_[index], command) ? requestFor(index * kPageSize, command) : nullptr;

  writeSlot(index, slot);

  // The request goes when the last page it covers stops waiting on it, which for a request that
  // covers one page is now. Whoever asked is woken by the caller, outside the lock.
  if (request && !stillPending(*request)) {
    finished = PagerRequestRef(request);
    retire(*request);
  }

  return finished;
}

bool Pageset::stillPending(const PagerRequest &request) const {
  auto first = request.offset() / kPageSize;
  auto count = request.length() / kPageSize;

  for (size_t i = 0; i < count; ++i) {
    if (awaiting(slots_[first + i], request.command())) {
      return true;
    }
  }

  return false;
}

bool Pageset::setVolatile(bool wanted) {
  // Only memory the kernel produces itself. A pager's pages are already reclaimable and a fixed
  // pageset's were never the kernel's to drop.
  if (source_ != Source::kZero) {
    throw InvalidOperationException();
  }

  bool retained;
  {
    Spinlock::Region lock(pagesLock_);
    retained = !purged_;
    if (volatile_ == wanted) {
      return retained;
    }

    // What the pageset is holding right now, which is what joins or leaves the memory the system
    // counts as available. Walked rather than kept, because it is walked only when the offer
    // changes and kept would mean maintaining a second count on the fault path.
    uint64_t held = 0;
    for (auto slot : slots_) {
      if (present(slot)) {
        ++held;
      }
    }

    volatile_ = wanted;
    if (wanted) {
      // A fresh offer, so what was dropped under the last one is not this one's business.
      purged_ = false;
      retained = true;
      CachedPages.fetch_add(held, std::memory_order_relaxed);
    } else {
      CachedPages.fetch_sub(held, std::memory_order_relaxed);
    }
  }

  // Outside the lock, because the list has its own and nothing may hold both. The window between
  // the flag and the list costs nothing either way: reclaimSome asks the flag, so a pageset on the
  // list that is no longer volatile refuses, and one that is volatile and not yet on the list is
  // simply not swept until it is.
  if (wanted) {
    reclaimableAdd(*this, true);
  } else {
    reclaimableRemove(*this);
  }

  return retained;
}

bool Pageset::detach(bool complete) {
  // False rather than a throw, and for the destructor's sake: this is one of the two things
  // ~Pageset does and a destructor that could throw is a destructor that must not be written this
  // way. A pageset with no pager has nothing to detach, and nothing that could ask reaches here
  // anyway -- pagerDetachPageset has already established that the pageset is one this pager made.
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

  // One page at a time avoids allocating in Pager::~Pager, where shutdown must not be able to stop
  // halfway because the kernel was already out of memory.
  for (size_t index = 0; index < slots_.size(); ++index) {
    PagerRequestRef request;
    {
      Spinlock::Region lock(pagesLock_);
      auto slot = slots_[index];
      if (!present(slot) && (tagOf(slot) != kFailed)) {
        request = settle(index, failedSlot(SystemCallError::kCanceled), PagerCommand::kRead);
      } else if (present(slot) && (slot & kWriting)) {
        // The page stays -- it is there and readable, and detaching does not take that away. What
        // goes is the question nobody is left to answer, and the writer waiting on it.
        request = settle(index, slot & ~kWriting, PagerCommand::kWrite);
        if (request) {
          request->refuse(SystemCallError::kCanceled);
        }
      }
    }

    if (request) {
      request->finish();
    }
  }

  if (complete && pager_->active()) {
    completion_->announce();
  } else {
    completion_->finish();
  }

  return true;
}
} // namespace desktop::kernel
