/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <cstring>
#include <kernel/pager.h>
#include <kernel/pageset.h>
#include <kernel/port.h>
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
size_t ReclaimableCount = 0;
Spinlock ReclaimLock;
} // namespace

void reclaimableAdd(Pageset &pageset) {
  Spinlock::Region lock(ReclaimLock);
  Reclaimable.push_back(pageset);
  ++ReclaimableCount;
}

void reclaimableRemove(Pageset &pageset) {
  Spinlock::Region lock(ReclaimLock);
  if (pageset.ReclaimHook::is_linked()) {
    Reclaimable.erase(Reclaimable.iterator_to(pageset));
    --ReclaimableCount;
  }
}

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

  case Ownership::kPages:
    for (auto slot : slots_) {
      if (present(slot)) {
        freePage(slot);
      }
    }
    break;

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

  return (new Pageset(Source::kZero, Ownership::kPages, rounded, true, 0, std::move(slots), nullptr,
                      0, nullptr))
      ->makeShared<Pageset>();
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
  reclaimableAdd(*created);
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
      slots_[slot] = kAllocated;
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

void Pageset::revoke(size_t offset, physaddr_t frame) {
  // Copied out and let go of, because what follows takes an address space's region lock and this
  // lock is taken inside one. Sized outside the lock and filled inside it, there being no
  // allocating under a spinlock -- and retried if the list grew in between, which is the one thing
  // that can make the room too small.
  std::vector<VmarRef> mappers;

  for (;;) {
    size_t wanted = 0;
    {
      Spinlock::Region lock(mappingsLock_);
      wanted = mappingCount_;
      if (mappers.capacity() >= wanted) {
        for (auto &mapping : mappings_) {
          mappers.emplace_back(mapping.vmar);
        }

        break;
      }
    }

    mappers.reserve(wanted + 4);
  }

  // A reference to each was taken above, so none of them can be destroyed while this runs -- which
  // is what makes it safe to have let the list go.
  for (const auto &vmar : mappers) {
    vmar->space().revokeIn(*vmar, *this, offset, frame);
  }
}

PagerRequest *Pageset::requestFor(size_t at) const {
  for (const auto &request : outstanding_) {
    if (request.covers(at)) {
      return const_cast<PagerRequest *>(&request);
    }
  }

  return nullptr;
}

void Pageset::retire(PagerRequest &request) {
  outstanding_.erase(outstanding_.iterator_to(request));
  intrusive_ptr_release(&request);
}

PagesetFault Pageset::fault(size_t offset, bool allowPager) {
  // A mapping cannot reach past the end of what it maps, so this is the check that says a bug
  // somewhere else produces no page rather than reading off the end of the pageset.
  if (offset >= size_) {
    return {PagesetFault::Kind::kAbsent};
  }

  auto index = offset / kPageSize;

  // Arithmetic, and every page of it is there. No table, no lock, nothing to produce.
  if (source_ == Source::kFixed) {
    return {PagesetFault::Kind::kReady, base_ + index * kPageSize};
  }

  if (source_ == Source::kZero) {
    Spinlock::Region lock(pagesLock_);
    return produce(index);
  }

  // A page the pager has not been asked for needs a request, and making one allocates -- so the run
  // it will cover is worked out here, the request is made outside the lock, and what it really
  // claims is settled when the lock comes back.
  size_t run = 0;
  {
    Spinlock::Region lock(pagesLock_);
    auto answer = produce(index);
    if ((answer.kind != PagesetFault::Kind::kWait) || answer.request || !allowPager) {
      return answer;
    }

    run = missingRun(index);
  }

  auto port = pager_->port();
  if (!port) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  auto candidate =
      PagerRequest::create(std::move(port), key_, PagerCommand::kRead, offset, run * kPageSize);

  Spinlock::Region lock(pagesLock_);
  if (detached_) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }

  // Only the pages nobody has asked about, which may be fewer than the run was: what changed in
  // between is another faulter claiming some of them, and those are already waiting on a request of
  // their own. The request says what it claimed rather than what it hoped for, because what it
  // covers is what decides when it is finished with.
  size_t claimed = 0;
  while ((claimed < run) && (slots_[index + claimed] == kAllocated)) {
    slots_[index + claimed] = kPending;
    ++claimed;
  }

  if (claimed) {
    candidate->shorten(claimed * kPageSize);
    outstanding_.push_back(*candidate);

    // The list keeps the request alive on its own, because a pending slot is eight bytes and has
    // nowhere to put a reference. Released by retire() or by the destructor.
    intrusive_ptr_add_ref(candidate.get());
  }

  return produce(index);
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

PagesetFault Pageset::produce(size_t index) {
  auto slot = slots_[index];

  if (present(slot)) {
    return {PagesetFault::Kind::kReady, slot};
  }

  switch (tagOf(slot)) {
  case kUnallocated:
    return {PagesetFault::Kind::kAbsent};

  case kAllocated:
    if (source_ == Source::kZero) {
      // Zeroed, because this page has never been anywhere and the process about to see it has no
      // claim on whatever was in it. Under the lock, so that two processors faulting on the same
      // offset agree on which page it is rather than each producing one and one of them leaking.
      slots_[index] = allocatePage(true);
      return {PagesetFault::Kind::kReady, slots_[index]};
    }

    // A page of a detached pageset that never arrived is one that never will.
    if (detached_) {
      return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
    }

    // Nobody has asked the pager yet, so there is nothing to wait on. fault() is where that turns
    // into a request, and where a caller that may not make one is told no.
    return {PagesetFault::Kind::kWait};

  case kPending: {
    auto *request = requestFor(index * kPageSize);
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

  auto page = fault(offset, false);
  if (page.kind != PagesetFault::Kind::kReady) {
    return false;
  }

  memcpy(destination, physicalAddressToVirtual(page.physical), kPageSize);
  return true;
}

size_t Pageset::reclaimSome(size_t wanted) {
  if ((source_ != Source::kPager) || !wanted) {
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
      if (detached_ || !present(slots_[index])) {
        continue;
      }

      // Claimed and empty again, which for a pager source is a page to ask for once more.
      //
      // Emptied before the entries are taken down rather than after, and that order is what makes
      // this need no waiting at all: a faulter arriving in between asks the pager and is given a
      // page of its own, and the revoke below cannot touch it because it names the frame this took.
      frame = slots_[index];
      slots_[index] = kAllocated;
    }

    revoke(index * kPageSize, frame);
    freePage(frame);
    ++freed;
  }

  return freed;
}

physaddr_t Pageset::takePage(size_t offset) {
  if ((offset % kPageSize) || (offset >= size_) || (source_ == Source::kFixed)) {
    return 0;
  }

  Spinlock::Region lock(pagesLock_);
  auto &slot = slots_[offset / kPageSize];
  if (!present(slot)) {
    return 0;
  }

  auto frame = slot;

  // Claimed and empty, which for a zero source is a page of zeroes next time and for a pager source
  // is a page to ask for again.
  slot = kAllocated;
  return frame;
}

void Pageset::supply(size_t offset, Pageset &from, size_t fromOffset, size_t size) {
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
  std::vector<PagerRequestRef> wake;

  try {
    for (size_t i = 0; i < count; ++i) {
      auto at = fromOffset + i * kPageSize;

      // A page the source has not produced yet is produced now, which is what makes supplying out
      // of a buffer nothing wrote to a page of zeroes rather than a failure.
      auto page = from.fault(at, false);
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
      wake.push_back(settle(first + i, arrived[i]));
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
  std::vector<PagerRequestRef> wake;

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
      wake.push_back(settle(first + i, failedSlot(error)));
    }
  }

  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

PagerRequestRef Pageset::settle(size_t index, physaddr_t slot) {
  PagerRequestRef finished;
  auto *request = (tagOf(slots_[index]) == kPending) ? requestFor(index * kPageSize) : nullptr;

  slots_[index] = slot;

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
    if (tagOf(slots_[first + i]) == kPending) {
      return true;
    }
  }

  return false;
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
        request = settle(index, failedSlot(SystemCallError::kCanceled));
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
