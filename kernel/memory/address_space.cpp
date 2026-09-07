/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/pager.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <new>
#include <utility>

namespace desktop::kernel {

static AddressSpace *SystemAddressSpace;

AddressSpace::AddressSpace(physaddr_t root, bool owned) : root_(root), owned_(owned) {}

AddressSpace::~AddressSpace() {
  if (!owned_) {
    return;
  }

  // The reservations need no unwinding here. Each one holds a reference to this, so none can still
  // exist, and destroyUserAddressSpace collects every page they produced along with everything
  // else in the lower half.
  //
  // Freeing tables that a processor is loaded on would leave it translating through pages that have
  // gone back to the free list, and the next allocation zeroes them. Every processor has to be off
  // these tables before any of them is released, not just this one: a thread of the dead process
  // was last running somewhere, and nothing moves that processor's cr3 until it switches threads.
  abandonAddressSpace(root_, SystemAddressSpace->root());

  destroyUserAddressSpace(root_);
}

void AddressSpace::addPages(const PageTableChange &change, bool owned) {
  resident_.fetch_add(change.pages, std::memory_order_relaxed);
  tables_.fetch_add(change.tables, std::memory_order_relaxed);
  if (owned) {
    private_.fetch_add(change.pages, std::memory_order_relaxed);
  }
}

void AddressSpace::removePages(const PageRelease &release) {
  resident_.fetch_sub(release.pages, std::memory_order_relaxed);
  private_.fetch_sub(release.owned, std::memory_order_relaxed);
  compressed_.fetch_sub(release.compressed, std::memory_order_relaxed);
}

void AddressSpace::adoptPage() { private_.fetch_add(1, std::memory_order_relaxed); }

void AddressSpace::compressPage() {
  resident_.fetch_sub(1, std::memory_order_relaxed);
  private_.fetch_sub(1, std::memory_order_relaxed);
  compressed_.fetch_add(1, std::memory_order_relaxed);
}

void AddressSpace::decompressPage() {
  resident_.fetch_add(1, std::memory_order_relaxed);
  private_.fetch_add(1, std::memory_order_relaxed);
  compressed_.fetch_sub(1, std::memory_order_relaxed);
}

uint64_t AddressSpace::residentPages() const { return resident_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::privatePages() const { return private_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::tablePages() const { return tables_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::compressedPages() const {
  return compressed_.load(std::memory_order_relaxed);
}

void AddressSpace::allocate(void *address, size_t size, MemoryPermissions permissions) {
  // Every page of these is produced here and belongs to this address space, which is what the
  // kernel's own loader places an image and a stack with.
  addPages(allocateUserPages(root_, address, size, permissions), true);
}

uintptr_t AddressSpace::allocateIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                                   MemoryPermissions permissions) {
  Spinlock::Region lock(regionLock_);
  return vmar.allocate(requestedStart, size, permissions);
}

// How many times a copy that lost a page under it starts over.
//
// More than one because the page has to be produced again before the copy can finish, and a bound
// because a range that keeps losing pages is a range something is taking apart as fast as this
// puts it back -- at which point reporting the pointer is the honest answer. Two attempts would
// do for a single loss; four leaves room for a range of several pages losing one each.
constexpr unsigned kCopyAttempts = 4;

void AddressSpace::copyIn(void *address, const void *source, size_t size) {
  // A pointer isWritable validated can have lost its page before the copy reaches it. Reclaim takes
  // a pageset's page out of every mapping without asking the address space it took it from, so the
  // window between the check and the copy is a real one -- and it is the process's own out
  // parameter, which is not a bad pointer and must not be reported as one.
  //
  // The copy is attempted before the range is touched rather than after, so that the ordinary call
  // walks the tables once. It also keeps the kernel's own loader working: it places an image
  // outside the reservation system, where there is nothing for a fault to resolve against, and a
  // copy into pages that are already there never asks.
  for (unsigned attempt = 0; attempt < kCopyAttempts; ++attempt) {
    if (copyToUserAddressSpace(root_, address, source, size)) {
      return;
    }

    // Starting over recopies what the failed attempt already wrote, which costs a memcpy and
    // changes nothing: the source is the caller's and has not moved.
    touch(address, size, true);
  }

  throw AccessViolationException();
}

bool AddressSpace::copyOut(void *destination, const void *address, size_t size) {
  // The same race in the other direction, and the same answer. False here reaches the caller as a
  // bad pointer, so a page that was merely reclaimed has to be produced again rather than reported.
  for (unsigned attempt = 0; attempt < kCopyAttempts; ++attempt) {
    if (copyFromUserAddressSpace(root_, destination, address, size)) {
      return true;
    }

    if (!touch(address, size, false)) {
      return false;
    }
  }

  return false;
}

AddressSpaceRef AddressSpace::create() {
  return (new AddressSpace(createUserAddressSpace(), true))->makeShared<AddressSpace>();
}

AddressSpaceRef AddressSpace::createSystem() {
  if (SystemAddressSpace) {
    throw InvalidOperationException();
  }

  auto space = (new AddressSpace(currentPageDirectory(), false))->makeShared<AddressSpace>();

  // The kernel's address space outlives every reference to it, and the destructor above reaches for
  // it while releasing somebody else's.
  SystemAddressSpace = space.get();
  SystemAddressSpace->reference();
  return space;
}

AddressSpace::FaultResult AddressSpace::fault(void *address, bool write, bool fetch,
                                              bool allowPager) {
  // Unlike the scheduling record, this one costs a clock read at each end, which is why it is
  // behind a category of its own rather than left on. A fault that reaches a pager is milliseconds
  // and a fault that does not is nothing, and the difference between them is most of what this
  // category is for.
  KERNEL_TRACE_SCOPE(TraceCategory::kPager, "fault");

  auto page = reinterpret_cast<uintptr_t>(pageAlign(address));

  // findUserPte asserts on anything the lower half does not contain, and a reservation is never
  // placed outside it, so this is a refusal rather than a check.
  if (page >= kUserAddressLimit) {
    return {false, SystemCallError::kAccess};
  }

  // What one shortage gives back. Long enough to cover this fault's run and the ones immediately
  // behind it, so that a burst of them sweeps once rather than once a page.
  constexpr size_t kFaultReclaim = 64;

  // One sweep and one killing, each tried once. A fault still short after everything reclaimable
  // has been given back and the largest process has been ended is short of memory that does not
  // exist, and asking again would only spin.
  auto swept = false;
  auto killed = false;

  // Gives the file cache back, and says whether it gave anything. Called from inside the handlers
  // below rather than around them: reclaimPages reaches into address spaces and so must not run
  // under regionLock_, which unwinding has released by the time a handler runs.
  auto sweep = [&swept, &killed]() {
    if (!swept) {
      swept = true;
      if (reclaimPages(kFaultReclaim)) {
        countFaultReclaim();
        return true;
      }
    }

    // Nothing left to give back, so something has to go. Last, and only once: if the machine is
    // still short after this, it is short of memory that is not there to be had.
    if (killed) {
      return false;
    }

    killed = true;
    return killLargestProcess();
  };

  for (;;) {
    Vmar::FaultAnswer answer{Vmar::FaultAnswer::Kind::kRejected};
    try {
      Spinlock::Region lock(regionLock_);
      auto region = regions_.find(page);
      if (!region) {
        return {false, SystemCallError::kAccess};
      }

      answer = region->payload->fault(page, write, fetch, allowPager);
    } catch (const OutOfMemoryException &) {
      // A page the machine does not have this instant is not a page it cannot produce. The file
      // cache holds pages that can be fetched again, and giving some of them back is what this
      // fault is owed before anything is told no. Rethrown when there is nothing to take, so that a
      // real shortage reads exactly as it did before.
      if (!sweep()) {
        throw;
      }

      continue;
    } catch (const std::bad_alloc &) {
      // The same shortage reached through the kernel heap, which grows out of the same pages.
      if (!sweep()) {
        throw;
      }

      continue;
    }

    if (answer.kind == Vmar::FaultAnswer::Kind::kResolved) {
      return {true, SystemCallError::kSuccess};
    }
    if (answer.kind == Vmar::FaultAnswer::Kind::kRejected) {
      return {false, answer.error};
    }

    // A nonblocking lookup reports the state without manufacturing a request. Hardware faults are
    // the only callers allowed to reach the wait below.
    if (!allowPager || !answer.request) {
      return {false, SystemCallError::kAccess};
    }

    answer.request->announce();
    if (!answer.request->wait()) {
      return {false, SystemCallError::kCanceled};
    }

    // The one thing carried across the wait rather than started over for. A pager that refused to
    // find anywhere for a page's bytes to go has answered *this* request, and there is no state
    // left behind saying so -- deliberately, because a volume that is full now may not be later.
    // Looking again would find the page exactly as it was and ask the same question for ever.
    if (auto refused = answer.request->error(); refused != SystemCallError::kSuccess) {
      return {false, refused};
    }
    // Supply, failure, detach, unmap and protection changes all wake through the same request.
    // Start over rather than trusting any mapping state observed before the wait.
  }
}

void AddressSpace::free(void *address, size_t size) {
  removePages(freeUserPages(root_, address, size));
}

bool AddressSpace::isSystem() const { return !owned_; }

uintptr_t AddressSpace::mapIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                              MemoryPermissions permissions, MemoryCache cache, PagesetRef pageset,
                              size_t pagesetOffset) {
  Spinlock::Region lock(regionLock_);
  return vmar.map(requestedStart, size, permissions, cache, std::move(pageset), pagesetOffset);
}

bool AddressSpace::protectIn(Vmar &vmar, uintptr_t start, size_t size,
                             MemoryPermissions permissions) {
  Spinlock::Region lock(regionLock_);
  return vmar.protect(start, size, permissions);
}

void AddressSpace::revokeIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.revoke(pageset, offset, frame);
}

void AddressSpace::writeProtectIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                                  physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.writeProtect(pageset, offset, frame);
}

physaddr_t AddressSpace::physicalAddress(void *address) {
  return userPhysicalAddress(root_, address);
}

uintptr_t AddressSpace::reserve(uintptr_t requestedStart, size_t size, VmarRef &vmar) {
  auto rounded = alignUp(size, kPageSize);
  if (!size || (rounded < size) || (requestedStart % kPageSize)) {
    throw InvalidParameterException();
  }

  // Built before the lock is taken, because constructing one allocates and because the address it
  // will be given is not known until the search below has run.
  auto reservation = Vmar::create(makeShared<AddressSpace>());
  uintptr_t address;

  {
    Spinlock::Region lock(regionLock_);

    if (requestedStart) {
      // Asked before allocateAt, which refuses both this and an overlap, so that a caller can tell
      // an address outside the arena from one that is inside it and taken. Vmar::map draws the same
      // distinction for the same reason.
      if ((requestedStart < regions_.start()) || (requestedStart >= regions_.limit()) ||
          (rounded > regions_.limit() - requestedStart)) {
        throw OutOfBoundsException();
      }

      // No guard here, unlike below. The gap is part of choosing an address, and this address was
      // chosen elsewhere: a loader placing an image reserves where the image says, and two segments
      // the linker left in adjacent pages have nowhere to put a page between them.
      if (!regions_.allocateAt(requestedStart, rounded, reservation.get())) {
        throw AlreadyExistsException();
      }

      address = requestedStart;
    } else {
      // A page of untouched address space after each reservation, so that running off the end of
      // one faults instead of reaching the next.
      address = regions_.allocate(rounded, kPageSize, reservation.get());
    }

    if (address) {
      reservation->attach(address, address + rounded);
    }
  }

  // The reference to an unplaced reservation drops here rather than under the lock. ~Vmar returns
  // without taking it in that case, but the ordering is worth not depending on.
  if (!address) {
    return 0;
  }

  vmar = std::move(reservation);
  return address;
}

void AddressSpace::releaseIn(Vmar &vmar, uintptr_t start, size_t size) {
  Spinlock::Region lock(regionLock_);
  vmar.release(start, size);
}

physaddr_t AddressSpace::root() const { return root_; }

void AddressSpace::setArena(uintptr_t start, uintptr_t limit) {
  if ((start >= limit) || (limit > kUserAddressLimit)) {
    throw InvalidParameterException();
  }

  Spinlock::Region lock(regionLock_);

  if (regions_.limit()) {
    throw InvalidOperationException();
  }

  regions_.reset(start, limit);
}

bool AddressSpace::touch(const void *address, size_t size, bool write) {
  if (!isUserRange(address, size)) {
    return false;
  }

  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);
    auto pte = findUserPte(root_, page);

    // A page that is there and takes the access needs nothing. One that refuses a write goes to
    // the fault path with the rest: it is either a page the process may not write, which fault
    // refuses, or a copy-on-write page, which fault copies.
    //
    // Which is the only place a write into user memory is measured against what the process may
    // write. copyToUserAddressSpace reaches the page through the direct map, where the entry's
    // write bit has no effect, so an out parameter aimed at a read only page would otherwise be
    // written -- and one aimed at a page still shown from a pageset would be written to the
    // pageset's copy of it.
    if (pte && pte->present() && (!write || pte->writable())) {
      continue;
    }

    // Taken one page at a time. The lock this ends up in does not recurse, and a range crossing
    // two reservations is a range each of them answers for separately.
    //
    // A page a pager has not supplied is waited for, the same as a load from that address waits: a
    // program that maps a file and hands part of it to a system call is not asking for anything the
    // hardware would refuse it. The exception is the thread answering that pager, which would be
    // waiting for itself -- see Thread::servicingPager.
    if (!fault(page, write, false, !currentThread()->servicingPager()).resolved) {
      return false;
    }
  }

  return true;
}

void AddressSpace::unreserve(Vmar &vmar) {
  Spinlock::Region lock(regionLock_);
  vmar.releaseAll();
  regions_.release(vmar.start_, vmar.limit_ - vmar.start_);
}
} // namespace desktop::kernel
