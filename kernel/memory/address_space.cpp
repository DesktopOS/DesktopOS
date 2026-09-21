/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/compress.h>
#include <kernel/pager.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <new>
#include <utility>

namespace desktop::kernel {

static AddressSpace *SystemAddressSpace;

// How many pages one sweep of one address space looks at, whether or not it compresses them.
//
// Pages that are there, not addresses that could have been: the walk skips absent tables whole, so
// empty address space costs a lookup per two megabytes of it and does not come out of this. That
// is what makes the bound mean the same thing to a process holding sixteen megabytes low down and
// to one holding it half a gigabyte up -- before the walk could skip, the second was never reached
// at all, because a sweep spent its whole budget stepping through the nothing in between.
constexpr size_t kCompressLook = 4096;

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
  compressedBytes_.fetch_sub(release.compressedBytes, std::memory_order_relaxed);
}

void AddressSpace::adoptPage() { private_.fetch_add(1, std::memory_order_relaxed); }

void AddressSpace::compressPage(size_t bytes) {
  resident_.fetch_sub(1, std::memory_order_relaxed);
  private_.fetch_sub(1, std::memory_order_relaxed);
  compressed_.fetch_add(1, std::memory_order_relaxed);
  compressedBytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void AddressSpace::decompressPage(size_t bytes) {
  resident_.fetch_add(1, std::memory_order_relaxed);
  private_.fetch_add(1, std::memory_order_relaxed);
  compressed_.fetch_sub(1, std::memory_order_relaxed);
  compressedBytes_.fetch_sub(bytes, std::memory_order_relaxed);
}

uint64_t AddressSpace::residentPages() const { return resident_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::privatePages() const { return private_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::tablePages() const { return tables_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::compressedPages() const {
  return compressed_.load(std::memory_order_relaxed);
}

uint64_t AddressSpace::compressedBytes() const {
  return compressedBytes_.load(std::memory_order_relaxed);
}

void AddressSpace::setPageLimit(uint64_t pages) {
  pageLimit_.store(pages, std::memory_order_relaxed);
}

uint64_t AddressSpace::pageLimit() const { return pageLimit_.load(std::memory_order_relaxed); }

bool AddressSpace::overPageLimit() const {
  auto limit = pageLimit_.load(std::memory_order_relaxed);
  return limit && ((privatePages() + compressedPages()) >= limit);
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
    {
      // Under the region lock, which is what makes the page stay still for the length of the copy.
      // Producing it is not enough: reaching it through the direct map takes no lock at all, so a
      // sweep could take the entry down, free the frame and have the allocator hand it to another
      // processor while this was part way through writing into it. Everything that takes a page out
      // of an address space -- reclaim, compression, a release -- goes through this lock, so
      // holding it is the whole of the answer.
      //
      // The copy itself is a memcpy of what a system call is reporting, which is a few bytes for
      // most callers and a message for the largest. Vmar::fault already copies a whole page under
      // this lock to take a copy-on-write copy.
      Spinlock::Region lock(regionLock_);
      if (copyToUserAddressSpace(root_, address, source, size)) {
        return;
      }
    }

    // Outside it, because producing a page is what the lock is for and this is the one thing here
    // that has to take it itself. Starting over recopies what the failed attempt already wrote,
    // which costs a memcpy and changes nothing: the source is the caller's and has not moved.
    touch(address, size, true);
  }

  throw AccessViolationException();
}

bool AddressSpace::copyOut(void *destination, const void *address, size_t size) {
  // The same race in the other direction, and the same answer. False here reaches the caller as a
  // bad pointer, so a page that was merely reclaimed has to be produced again rather than reported.
  for (unsigned attempt = 0; attempt < kCopyAttempts; ++attempt) {
    {
      // Held for the same reason, and it matters as much: a page freed under a read hands the
      // caller whatever the allocator has since put there, which is somebody else's memory.
      Spinlock::Region lock(regionLock_);
      if (copyFromUserAddressSpace(root_, destination, address, size)) {
        return true;
      }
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

  // A process that has reached its own limit is ended here rather than being told no, because a
  // limit that produced a failed allocation would be enforced by whatever the program does about
  // one -- and the program this bounds is a program that does not check.
  //
  // Only against a thread of the process itself. A loader building another process's memory faults
  // its pages in through a handle, and the limit is not the loader's to be ended by.
  //
  // The fault is refused only when this call is what ended the process. A process that is already
  // unwinding is over its limit at every fault it takes on the way to its trap return, and
  // refusing those would fail an unwind the machine has the memory to answer -- which is how a
  // victim's own dying fault used to take something else down with it.
  if (overPageLimit() && (&currentProcess()->addressSpace() == this) && endOverLimitProcess()) {
    return {false, SystemCallError::kNoMemory};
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

size_t AddressSpace::compressSome(size_t wanted) {
  // The system address space is the kernel's own and holds nothing a sweep may take.
  if (!owned_) {
    return 0;
  }

  size_t freed = 0;

  // Bounded by what it looks at as well as by what it gets, because a reservation is as large as
  // its owner asked for and is mostly empty address space: without this a sweep of a process that
  // reserved a gigabyte and touched a page would walk the gigabyte.
  size_t looked = kCompressLook;

  // Whether the walk ran off the end of the reservations rather than stopping part way. Only then
  // does the cursor go back to the beginning: one that was reset because the sweep had got what it
  // wanted would start again from the same place every time, and the first spans of a process are
  // its image -- copy-on-write pages it has not written, which are the pageset's and not its own.
  // That is a sweep that walks the same unproductive addresses for ever and never reaches the heap.
  auto wrapped = true;

  {
    Spinlock::Region lock(regionLock_);

    for (const auto &region : regions_) {
      if ((freed >= wanted) || !looked) {
        wrapped = false;
        break;
      }

      if (region.limit <= compressCursor_) {
        continue;
      }

      freed += region.payload->compressSome(wanted - freed, compressCursor_, looked);
    }

    // Exhausting the budget on the last reservation ends the loop the same way running out of
    // reservations does, and the two mean opposite things. Without this a process with one
    // reservation -- which is every process, the C library placing every mapping in the one the
    // Loader hands it -- would reset its cursor on every sweep and walk the same first pages of
    // its heap for ever, never reaching anything mapped above them.
    if (!looked) {
      wrapped = false;
    }

    if (wrapped) {
      compressCursor_ = 0;
    }
  }

  return freed;
}

void AddressSpace::revokeIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.revoke(pageset, offset, frame);
}

void AddressSpace::revokeAllIn(Vmar &vmar, const Pageset &pageset) {
  Spinlock::Region lock(regionLock_);
  vmar.revokeAll(pageset);
}

void AddressSpace::writeProtectIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                                  physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.writeProtect(pageset, offset, frame);
}

AddressSpace::FutexWord::FutexWord(AddressSpace &space, void *address) : lock_(space.regionLock_) {
  // Four byte alignment, because a word straddling two pages is on two frames and the direct-map
  // pointer below would only reach the first of them.
  if (!isUserRange(address, sizeof(int)) || (reinterpret_cast<uintptr_t>(address) % sizeof(int))) {
    return;
  }

  auto page = pageAlign(address);
  auto pte = findUserPte(space.root_, page);
  if (!pte || !pte->present() || !pte->writable()) {
    return;
  }

  if (!space.futexKeyLocked(address, key_)) {
    return;
  }

  // The kernel's own mapping of the word, because the compare it is read for has to happen under
  // the queue lock a waker takes, and reaching user memory through the caller's mapping can fault.
  value_ = static_cast<const int *>(physicalAddressToVirtual(
      pte->physicalAddress() + (reinterpret_cast<uintptr_t>(address) % kPageSize)));
}

bool AddressSpace::futexKey(void *address, FutexKey &key) {
  if (!isUserRange(address, sizeof(int)) || (reinterpret_cast<uintptr_t>(address) % sizeof(int))) {
    return false;
  }

  Spinlock::Region lock(regionLock_);
  return futexKeyLocked(address, key);
}

bool AddressSpace::futexKeyLocked(void *address, FutexKey &key) {
  auto page = pageAlign(address);

  if (auto region = regions_.find(reinterpret_cast<uintptr_t>(page))) {
    return region->payload->futexKey(reinterpret_cast<uintptr_t>(address), key);
  }

  // The image and the entry stack of the process the kernel starts itself, which loadInitialProcess
  // places outside the arena and so outside the reservation system: there is no record here saying
  // what backs them. They are that address space's own -- an image is written straight into one set
  // of tables and no handle names it -- so they are named the way anonymous memory is, and the
  // entry says whether the process may write them because there is no record to ask.
  auto pte = findUserPte(root_, page);
  if (!pte || !pte->present() || !pte->writable()) {
    return false;
  }

  key = {reinterpret_cast<uintptr_t>(this), reinterpret_cast<uintptr_t>(address)};
  return true;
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
