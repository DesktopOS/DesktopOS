/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/compress.h>
#include <kernel/pager.h>
#include <kernel/random.h>
#include <kernel/trace.h>
#include <kernel/vmar.h>
#include <new>
#include <utility>

namespace desktop::kernel {

// The image half ends where a process's memory does, and automatic placement may fall back on it.
static_assert(kUserImageLimit == kUserMappingLimit);

static AddressSpace *SystemAddressSpace;

// Every address space's lazily freed pages together, for the pressure level and the sweep, which
// would otherwise have to ask each process.
static std::atomic<uint64_t> LazyPages;

uint64_t lazyPageCount() { return LazyPages.load(std::memory_order_relaxed); }

AddressSpace::AddressSpace(physaddr_t root, bool owned, bool guest)
    : userTables_(root, !owned, guest), owned_(owned) {}

AddressSpace::~AddressSpace() {
  if (!owned_) {
    return;
  }

  // Reservations need no unwinding here: each holds a reference to this, so none can still exist,
  // and destroyUserAddressSpace frees every page they produced.
  //
  // Every processor must be off these tables before they are freed, not just this one. A processor
  // that last ran a thread of this process keeps it loaded until it switches threads, and would
  // translate through freed pages that the next allocation zeroes.
  abandonAddressSpace(userTables_, SystemAddressSpace->tables());

  // Every reservation released its pages as it went, lazily freed ones included, so this is zero
  // unless a page outside the reservations was somehow marked.
  LazyPages.fetch_sub(lazy_.load(std::memory_order_relaxed), std::memory_order_relaxed);

  destroyUserAddressSpace(userTables_.root);
}

void AddressSpace::addPages(const PageTableChange &change, bool owned) {
  resident_.fetch_add(change.pages, std::memory_order_relaxed);
  tables_.fetch_add(change.tables, std::memory_order_relaxed);
  if (guest_ && change.tables) {
    tableCharge_.grow(change.tables * kPageSize);
  }
  if (owned) {
    private_.fetch_add(change.pages, std::memory_order_relaxed);
  }
}

void AddressSpace::removePages(const PageRelease &release) {
  resident_.fetch_sub(release.pages, std::memory_order_relaxed);
  private_.fetch_sub(release.owned, std::memory_order_relaxed);
  compressed_.fetch_sub(release.compressed, std::memory_order_relaxed);
  compressedBytes_.fetch_sub(release.compressedBytes, std::memory_order_relaxed);
  tables_.fetch_sub(release.tables, std::memory_order_relaxed);
  if (guest_ && release.tables) {
    tableCharge_.shrink(release.tables * kPageSize);
  }
  if (release.lazy) {
    lazy_.fetch_sub(release.lazy, std::memory_order_relaxed);
    LazyPages.fetch_sub(release.lazy, std::memory_order_relaxed);
  }
}

void AddressSpace::lazyFreed(const PageRelease &release) {
  resident_.fetch_sub(release.lazy, std::memory_order_relaxed);
  private_.fetch_sub(release.lazy, std::memory_order_relaxed);
  lazy_.fetch_add(release.lazy, std::memory_order_relaxed);
  LazyPages.fetch_add(release.lazy, std::memory_order_relaxed);
  compressed_.fetch_sub(release.compressed, std::memory_order_relaxed);
  compressedBytes_.fetch_sub(release.compressedBytes, std::memory_order_relaxed);
}

void AddressSpace::tookBackLazyPage() {
  resident_.fetch_add(1, std::memory_order_relaxed);
  private_.fetch_add(1, std::memory_order_relaxed);
  lazy_.fetch_sub(1, std::memory_order_relaxed);
  LazyPages.fetch_sub(1, std::memory_order_relaxed);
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

uint64_t AddressSpace::lazyPages() const { return lazy_.load(std::memory_order_relaxed); }

void AddressSpace::setPageLimit(uint64_t pages) {
  pageLimit_.store(pages, std::memory_order_relaxed);
}

uint64_t AddressSpace::pageLimit() const { return pageLimit_.load(std::memory_order_relaxed); }

uint64_t AddressSpace::ownedPages() const {
  auto owned = privatePages() + compressedPages() + tablePages();
  if (account_) {
    owned += account_->pagesetPages() + account_->pagesetCompressedPages();
  }

  return owned;
}

bool AddressSpace::overPageLimit() const {
  auto limit = pageLimit_.load(std::memory_order_relaxed);
  return limit && (ownedPages() >= limit);
}

void AddressSpace::allocate(void *address, size_t size, MemoryPermissions permissions,
                            const void *contents, size_t contentsSize) {
  assert(contentsSize <= size);

  // These pages are produced here and owned by this address space. They are outside the
  // reservation system, which reclaim and compression sweep, so they stay until freed.
  addPages(allocateUserPages(userTables_, address, size, permissions), true);

  // The image's code is written through the direct map, which instruction fetch through the
  // process's mapping need not see yet.
  auto executable = (permissions == MemoryPermissions::kReadExecute) ||
                    (permissions == MemoryPermissions::kReadWriteExecute);

  Spinlock::Region lock(regionLock_);
  [[maybe_unused]] auto placed = eachAliasLocked(address, contentsSize, Reach::kPlace,
                                                 [&](void *alias, size_t offset, size_t chunk) {
                                                   memcpy(alias, addPtr(contents, offset), chunk);
                                                   if (executable) {
                                                     synchronizeInstructions(alias, chunk);
                                                   }
                                                 });
  assert(placed);
}

void *AddressSpace::aliasLocked(const void *address, Reach reach) {
  // A system call's pointer can be anything, and findUserPte walks only the user half.
  if (reinterpret_cast<uintptr_t>(address) >= kUserAddressLimit) {
    return nullptr;
  }

  auto pte = findUserPte(userTables_.root, pageAlign(address));
  if (!pte || !pte->present() || !pte->user() || ((reach == Reach::kWrite) && !pte->writable())) {
    return nullptr;
  }

  auto physical = pte->physicalAddress();
  if (!isPhysicalMemory(physical)) {
    return nullptr;
  }

  return physicalAddressToVirtual(physical + pageOffset(reinterpret_cast<uintptr_t>(address)));
}

template <typename Use>
bool AddressSpace::eachAliasLocked(const void *address, size_t size, Reach reach, Use use) {
  if (!isUserRange(address, size)) {
    return false;
  }

  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  for (auto page = start; page < end; page += kPageSize) {
    if (!aliasLocked(reinterpret_cast<void *>(page), reach)) {
      return false;
    }
  }

  // A page at a time, since consecutive user pages are not physically consecutive.
  for (size_t done = 0; done < size;) {
    auto *at = addPtr(address, done);
    auto chunk = std::min(size - done, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(at)));
    use(aliasLocked(at, reach), done, chunk);
    done += chunk;
  }

  return true;
}

uintptr_t AddressSpace::allocateIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                                   MemoryPermissions permissions,
                                   MemoryPermissions maximumPermissions, size_t alignment,
                                   uint32_t options) {
  UnmappedPagesets unmapped;
  uintptr_t address;
  {
    Spinlock::Region lock(regionLock_);
    address = vmar.allocate(requestedStart, size, permissions, maximumPermissions, alignment,
                            options, unmapped);
  }

  // After the lock, as in releaseIn: a replaced pageset mapping can drop the pageset's last
  // reference.
  unmapped.clear_and_dispose([](PagesetMapping *entry) { delete entry; });
  return address;
}

// How many times an access that found a page it could not reach restarts.
//
// More than one because a page produced for the access can be taken again before the access
// reaches it: reclaim unmaps pageset pages, and the process's other threads can unmap or protect,
// at any time. Bounded because a range that keeps losing pages is being torn down as fast as it is
// restored, and reporting a bad pointer is then the right answer. Four allows a multi-page range to
// lose one page each.
constexpr unsigned kAccessAttempts = 4;

template <typename Use>
bool AddressSpace::throughAliases(const void *address, size_t size, Reach reach, Use use) {
  // Tried before touching the range, so the common case walks the tables once.
  for (unsigned attempt = 0; attempt < kAccessAttempts; ++attempt) {
    {
      // Held so the pages checked are the pages used. The direct map takes no lock, so without it a
      // sweep could free a frame for reuse by another processor mid-copy, or another thread could
      // map a read-only page, such as a library every process shares, where a writable one was
      // checked. Everything that removes or replaces pages takes this lock.
      //
      // What is done under it is a copy of a system call's arguments or result, a message at most.
      // Vmar::fault already copies a whole page under this lock for copy-on-write.
      Spinlock::Region lock(regionLock_);
      if (eachAliasLocked(address, size, reach, use)) {
        return true;
      }
    }

    // Outside the lock, since producing a page takes it.
    if (!touch(address, size, reach == Reach::kWrite)) {
      return false;
    }
  }

  return false;
}

void AddressSpace::copyIn(void *address, const void *source, size_t size) {
  if (!throughAliases(address, size, Reach::kWrite,
                      [source](void *alias, size_t offset, size_t chunk) {
                        memcpy(alias, addPtr(source, offset), chunk);
                      })) {
    throw AccessViolationException();
  }
}

bool AddressSpace::store(uint64_t *address, uint64_t value) {
  if (reinterpret_cast<uintptr_t>(address) & (sizeof(value) - 1)) {
    return false;
  }
  return throughAliases(address, sizeof(value), Reach::kWrite,
                        [value](void *alias, size_t, size_t) {
                          __atomic_store_n(static_cast<uint64_t *>(alias), value, __ATOMIC_RELEASE);
                        });
}

bool AddressSpace::copyOut(void *destination, const void *address, size_t size) {
  return throughAliases(address, size, Reach::kRead,
                        [destination](void *alias, size_t offset, size_t chunk) {
                          memcpy(addPtr(destination, offset), alias, chunk);
                        });
}

bool AddressSpace::maintainDataCache(const void *address, size_t size, bool invalidate) {
  if (!isUserRange(address, size)) {
    return false;
  }

  // A page at a time, so the lock is not held across a whole buffer's maintenance.
  for (size_t done = 0; done < size;) {
    auto *at = addPtr(address, done);
    auto chunk = std::min(size - done, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(at)));

    for (unsigned attempt = 0;; ++attempt) {
      {
        // By the process's own address rather than an alias: a GPU's buffers can be device memory,
        // which the direct map does not reach, and the maintenance must act on the lines the
        // process's mapping fills. The lock keeps the entry checked here in place, so the
        // instruction cannot fault.
        Spinlock::Region lock(regionLock_);
        auto pte = findUserPte(userTables_.root, pageAlign(at));
        if (pte && pte->present() && pte->user()) {
          if (invalidate) {
            invalidateDataCache(const_cast<void *>(at), chunk);
          } else {
            writebackDataCache(at, chunk);
          }
          break;
        }
      }

      // Produced as a read would produce it. Not touch, which refuses device memory.
      if ((attempt + 1 == kAccessAttempts) ||
          !fault(const_cast<void *>(at), false, false, !currentThread()->servicingPager())
               .resolved) {
        return false;
      }
    }

    done += chunk;
  }

  return true;
}

size_t AddressSpace::readMemory(uintptr_t address, void *buffer, size_t size, bool askPager) {
  size_t done = 0;
  auto copyTo = [&](void *alias, size_t offset, size_t chunk) {
    memcpy(addPtr(buffer, done + offset), alias, chunk);
  };

  while (done < size) {
    auto at = address + done;
    auto chunk = std::min(size - done, kPageSize - (at & (kPageSize - 1)));
    if (!isUserRange(reinterpret_cast<void *>(at), chunk)) {
      break;
    }

    auto copied = false;
    {
      Spinlock::Region lock(regionLock_);
      copied = eachAliasLocked(reinterpret_cast<void *>(at), chunk, Reach::kRead, copyTo);
    }

    // Produced as the process's own read would produce it, by its pager only if `askPager`.
    if (!copied && fault(reinterpret_cast<void *>(at), false, false, askPager).resolved) {
      Spinlock::Region lock(regionLock_);
      copied = eachAliasLocked(reinterpret_cast<void *>(at), chunk, Reach::kRead, copyTo);
    }

    if (!copied) {
      break;
    }

    done += chunk;
  }

  return done;
}

size_t AddressSpace::writeMemory(uintptr_t address, const void *buffer, size_t size,
                                 bool executableAllowed, bool askPager, bool &refused) {
  size_t done = 0;
  refused = false;

  while (done < size) {
    auto at = address + done;
    auto chunk = std::min(size - done, kPageSize - (at & (kPageSize - 1)));
    auto *page = pageAlign(reinterpret_cast<void *>(at));
    if (!isUserRange(reinterpret_cast<void *>(at), chunk)) {
      break;
    }

    // Brought in for reading first: a page the process may not write is still one it may read,
    // and the copy below needs it present.
    auto written = false;
    for (unsigned attempt = 0; (attempt < 2) && !written; ++attempt) {
      {
        Spinlock::Region lock(regionLock_);
        auto region = regions_.find(reinterpret_cast<uintptr_t>(page));
        if (region && !executableAllowed &&
            region->payload->isExecutable(reinterpret_cast<uintptr_t>(page))) {
          refused = true;
          break;
        }

        // Placed rather than written: the page is now this process's own copy, and a debugger
        // writes code and read-only data the process itself may not. Instructions are
        // synchronized through the alias written, while the lock keeps the page in place.
        if (region && region->payload->makePrivate(reinterpret_cast<uintptr_t>(page))) {
          written = eachAliasLocked(reinterpret_cast<void *>(at), chunk, Reach::kPlace,
                                    [&](void *alias, size_t, size_t length) {
                                      memcpy(alias, addPtr(buffer, done), length);
                                      synchronizeInstructions(alias, length);
                                    });
        }
      }

      if (!written && !fault(page, false, false, askPager).resolved) {
        break;
      }
    }

    if (!written) {
      break;
    }

    done += chunk;
  }

  return done;
}

size_t AddressSpace::regions(uintptr_t after, desktop::RegionEntry *entries, size_t count) {
  size_t found = 0;

  Spinlock::Region lock(regionLock_);
  for (const auto &span : regions_.within(after, regions_.limit())) {
    if (found == count) {
      break;
    }

    if (!span.payload->label_[0]) {
      continue;
    }

    auto &entry = entries[found++];
    entry = {};
    entry.start = span.start;
    entry.size = span.limit - span.start;
    entry.base = span.payload->labelBase_;
    static_assert(sizeof(entry.label) == sizeof(span.payload->label_));
    memcpy(entry.label, span.payload->label_, sizeof(entry.label));
  }

  return found;
}

AddressSpaceRef AddressSpace::create(uint64_t processId) {
  // Created first, so a failure leaves nothing to undo.
  auto account = MemoryAccount::create();
  auto space = (new AddressSpace(createUserAddressSpace(), true))->makeShared<AddressSpace>();
  space->processId_ = processId;
  space->account_ = std::move(account);
  space->regions_.charge().account = space->account_.get();
  return space;
}

AddressSpaceRef AddressSpace::createGuest(MemoryAccountRef account, VmarRef &whole) {
  auto space = (new AddressSpace(createGuestTables(), true, true))->makeShared<AddressSpace>();
  space->guest_ = true;
  space->account_ = std::move(account);
  space->regions_.charge().account = space->account_.get();

  // The tables createGuestTables made, for grow to add the rest to.
  if (!space->tableCharge_.take(space->account_.get(), kGuestTablePages * kPageSize)) {
    throw OutOfMemoryException();
  }

  auto vmar = Vmar::create(space);
  Spinlock::Region lock(space->regionLock_);
  space->regions_.reset(0, kUserAddressLimit);
  [[maybe_unused]] auto placed = space->regions_.allocateAt(0, kUserAddressLimit, vmar.get());
  assert(placed);
  vmar->attach(0, kUserAddressLimit);
  whole = std::move(vmar);
  return space;
}

AddressSpaceRef AddressSpace::createSystem() {
  if (SystemAddressSpace) {
    throw InvalidOperationException();
  }

  auto space = (new AddressSpace(currentPageDirectory(), false))->makeShared<AddressSpace>();

  // The kernel's address space outlives every reference to it, and the destructor above uses it
  // when releasing other address spaces.
  SystemAddressSpace = space.get();
  SystemAddressSpace->reference();
  return space;
}

AddressSpace::FaultResult AddressSpace::fault(void *address, bool write, bool fetch,
                                              bool allowPager) {
  // Unlike the scheduling record, this costs a clock read at each end, so it has its own category.
  // A fault that reaches a pager takes milliseconds and one that does not takes almost nothing;
  // telling them apart is the category's main purpose.
  KERNEL_TRACE_SCOPE(TraceCategory::kPager, "fault");

  auto page = reinterpret_cast<uintptr_t>(pageAlign(address));

  // findUserPte asserts on addresses outside the lower half, and reservations never are, so reject
  // rather than check.
  if (page >= kUserAddressLimit) {
    return {false, SystemCallError::kFault};
  }

  // A process at its limit is ended rather than having the fault refused: a refused fault would be
  // handled by whatever the program does on allocation failure, and the programs this is meant to
  // bound are ones that do not check.
  //
  // Only for threads of the process itself, or of the one that pays for a guest. A loader building
  // another process's memory faults pages in through a handle, and should not be ended for that
  // process's limit.
  //
  // The fault is refused only if this call ended the process. A process already exiting is over its
  // limit at every fault on the way to its trap return, and refusing those would fail an unwind
  // that has the memory it needs.
  auto &own = currentProcess()->addressSpace();
  if (own.overPageLimit() && ((&own == this) || (guest_ && (own.account() == account()))) &&
      endOverLimitProcess()) {
    return {false, SystemCallError::kNoMemory};
  }

  // A guest's tables are kernel memory, counted as they are made and refused here: pages placed far
  // apart cost three tables each.
  if (guest_ && account_->kernelLimit() && (account_->kernelBytes() >= account_->kernelLimit())) {
    return {false, SystemCallError::kNoMemory};
  }

  // Reclaims for as long as that frees anything, since another thread may take what a sweep freed,
  // then ends one process. A fault still short after both needs memory that does not exist, and
  // retrying would only spin.
  //
  // Called from inside the handlers below: both take address space locks, so they must not run
  // under regionLock_, which has been released by the time a handler runs.
  auto killed = false;
  auto sweep = [&killed]() {
    if (reclaimForAllocation()) {
      return true;
    }
    if (killed) {
      return false;
    }

    killed = true;
    return killLargestProcess();
  };

  // Whether to produce a block where one is wanted. Tried once, since where none can be had the
  // fault goes on with its page alone.
  auto blocks = true;

  for (;;) {
    Vmar::FaultAnswer answer{Vmar::FaultAnswer::Kind::kRejected};
    try {
      Spinlock::Region lock(regionLock_);
      auto region = regions_.find(page);
      if (!region) {
        return {false, SystemCallError::kFault};
      }

      answer = region->payload->fault(page, write, fetch, allowPager, blocks);
    } catch (const OutOfMemoryException &) {
      // Out of memory right now does not mean the page cannot be produced. The file cache holds
      // pages that can be refetched, so reclaim some before failing. Rethrow if nothing could be
      // freed, so a real shortage behaves as before.
      if (!sweep()) {
        throw;
      }

      continue;
    } catch (const std::bad_alloc &) {
      // The same shortage through the kernel heap, which grows from the same pages.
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
    if (answer.kind == Vmar::FaultAnswer::Kind::kBlock) {
      answer.pageset->produceBlock(answer.offset);
      blocks = false;
      continue;
    }

    // A nonblocking lookup reports state without creating a request. Only hardware faults may reach
    // the wait below.
    if (!allowPager || !answer.request) {
      return {false, SystemCallError::kFault};
    }

    answer.request->announce();
    if (!answer.request->wait()) {
      return {false, SystemCallError::kCanceled};
    }

    // The only result carried across the wait. A pager that failed to read the page, or refused to
    // allocate space for its data, has answered this request, and nothing records it on the page,
    // since the next read may succeed and a full volume may have space later. Retrying would find
    // the page unchanged and ask again forever.
    if (auto refused = answer.request->error(answer.offset); refused != SystemCallError::kSuccess) {
      return {false, refused};
    }
    // Supply, failure, detach, unmap and protection changes all wake through the same request.
    // Start over rather than trusting any mapping state observed before the wait.
  }
}

void AddressSpace::free(void *address, size_t size) {
  removePages(freeUserPages(userTables_, address, size));
}

bool AddressSpace::isSystem() const { return !owned_; }

uintptr_t AddressSpace::mapIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                              MemoryPermissions permissions, MemoryPermissions maximumPermissions,
                              MemoryCache cache, PagesetRef pageset, size_t pagesetOffset,
                              bool image) {
  Spinlock::Region lock(regionLock_);
  return vmar.map(requestedStart, size, permissions, maximumPermissions, cache, std::move(pageset),
                  pagesetOffset, image);
}

bool AddressSpace::protectIn(Vmar &vmar, uintptr_t start, size_t size,
                             MemoryPermissions permissions) {
  Spinlock::Region lock(regionLock_);
  return vmar.protect(start, size, permissions);
}

bool AddressSpace::decommitIn(Vmar &vmar, uintptr_t start, size_t size) {
  Spinlock::Region lock(regionLock_);
  return vmar.decommit(start, size);
}

bool AddressSpace::lazyFreeIn(Vmar &vmar, uintptr_t start, size_t size) {
  Spinlock::Region lock(regionLock_);
  return vmar.lazyFree(start, size);
}

size_t AddressSpace::dropLazy(size_t wanted) {
  // Pages freed per hold of the region lock. Each batch is 256 frees and eight invalidations at
  // most, so a fault in this process waits no longer than a release of a megabyte would make it.
  constexpr size_t kDropBatch = 256;

  // Past the end twice means every reservation was looked at from the start at least once: the
  // count may be ahead of what the walk can find while a release is under way.
  size_t freed = 0;
  int wraps = 0;
  while ((freed < wanted) && lazyPages() && (wraps < 2)) {
    size_t batch = std::min(wanted - freed, kDropBatch);
    size_t got = 0;
    auto reachedEnd = true;

    {
      Spinlock::Region lock(regionLock_);
      for (const auto &region : regions_.within(lazyCursor_, regions_.limit())) {
        got += region.payload->dropLazy(batch - got, lazyCursor_);
        if (got >= batch) {
          reachedEnd = false;
          break;
        }
      }

      if (reachedEnd) {
        lazyCursor_ = 0;
        ++wraps;
      }

      lazy_.fetch_sub(got, std::memory_order_relaxed);
      LazyPages.fetch_sub(got, std::memory_order_relaxed);
    }

    freed += got;
  }

  return freed;
}

bool AddressSpace::ranSince(uint64_t when) const {
  if (lastRan() + kRanStep >= when) {
    return true;
  }

  // Read without a lock, as compressPages reads them: a thread that starts running meanwhile makes
  // the answer a moment old.
  for (unsigned number = 0; number < processorCount(); ++number) {
    if (__atomic_load_n(&pcb(number)->pageDirectory, __ATOMIC_RELAXED) == root()) {
      return true;
    }
  }

  return false;
}

size_t AddressSpace::compressSome(size_t wanted, size_t &budget, uint64_t now, Take take) {
  // The system address space belongs to the kernel and has nothing a sweep may take.
  if (!owned_) {
    return 0;
  }

  size_t freed = 0;

  // Bounded by entries examined as well as pages freed, since reservations are mostly empty:
  // otherwise a process that reserved a gigabyte and touched one page would have the gigabyte
  // walked. The budget counts entries, not addresses: the walk skips absent tables whole, costing
  // one lookup per 2 MB of empty space that does not count against it.
  size_t looked = budget;
  auto examining = looked;
  if (!walkStarted_) {
    walkStarted_ = now;
  }

  // A run at a time, releasing the lock between runs: every fault, system call copy and futex of
  // this process waits for it, so holding it across the whole walk would stall them for as long as
  // compressing thousands of pages takes. The reservation found at the cursor is looked up again
  // each time, since another thread may change the reservations in between.
  //
  // The cursor wraps only once the walk has passed the last reservation. Resetting it whenever the
  // sweep got what it wanted would restart from the same place each time, and a process's first
  // spans are its image (unwritten copy-on-write pages that belong to the pageset), so the sweep
  // would keep walking them and never reach the heap. The same goes for running out of budget on
  // the last reservation: every process has one reservation (the C library places everything in
  // the one the Loader provides), so wrapping then would keep the sweep in the first pages of its
  // heap.
  while (((freed < wanted) || (take == Take::kNone)) && looked) {
    Spinlock::Region lock(regionLock_);

    Vmar *region = nullptr;
    for (const auto &found : regions_.within(compressCursor_, regions_.limit())) {
      region = found.payload;
      break;
    }

    if (!region) {
      // A walk has ended. One that took nothing and left nothing in use found every page
      // compressed, lazily freed, shared or not compressing, and only the process running again can
      // change that.
      compressCursor_ = 0;
      spentSince_ = (walkTaken_ || walkLeft_) ? 0 : walkStarted_;
      walkStarted_ = now;
      walkEnded_ = now;
      walkTaken_ = 0;
      walkLeft_ = 0;
      ++walks_;
      break;
    }

    auto took = region->compressRun(wanted - freed, compressCursor_, looked,
                                    (walks_ % kRetryWalks) == 0, take, walkLeft_);
    freed += took;
    walkTaken_ += took;
  }

  budget -= examining - looked;
  return freed;
}

void AddressSpace::revokeIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.revoke(pageset, offset, frame);
}

void AddressSpace::revokeRunIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                               const physaddr_t *frames, size_t count) {
  Spinlock::Region lock(regionLock_);
  vmar.revokeRun(pageset, offset, frames, count);
}

void AddressSpace::revokeAllIn(Vmar &vmar, const Pageset &pageset) {
  Spinlock::Region lock(regionLock_);
  vmar.revokeAll(pageset);
}

uint64_t AddressSpace::takeAccessesIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                                      const physaddr_t *frames, size_t count) {
  Spinlock::Region lock(regionLock_);
  return vmar.takeAccesses(pageset, offset, frames, count);
}

void AddressSpace::writeProtectIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                                  physaddr_t frame) {
  Spinlock::Region lock(regionLock_);
  vmar.writeProtect(pageset, offset, frame);
}

AddressSpace::FutexWord::FutexWord(AddressSpace &space, void *address) : lock_(space.regionLock_) {
  // Four-byte aligned, since a word straddling two pages spans two frames and the direct map
  // pointer below would only reach the first.
  if (!isUserRange(address, sizeof(int)) || (reinterpret_cast<uintptr_t>(address) % sizeof(int))) {
    return;
  }

  // Read through the kernel's mapping because the comparison must happen under the queue lock the
  // waker takes, and reading through the caller's mapping could fault.
  auto value = space.aliasLocked(address, Reach::kRead);
  if (!value || !space.futexKeyLocked(address, key_)) {
    return;
  }

  value_ = static_cast<const int *>(value);
}

bool AddressSpace::futexKey(void *address, FutexKey &key) {
  if (!isUserRange(address, sizeof(int)) || (reinterpret_cast<uintptr_t>(address) % sizeof(int))) {
    return false;
  }

  // Shared: finding the key only reads the reservations, so wakes in one process do not queue
  // behind each other or behind its other system calls' lookups.
  Spinlock::Region lock(regionLock_, Spinlock::Access::kShared);
  return futexKeyLocked(address, key);
}

bool AddressSpace::futexKeyLocked(void *address, FutexKey &key) {
  auto page = pageAlign(address);

  if (auto region = regions_.find(reinterpret_cast<uintptr_t>(page))) {
    return region->payload->futexKey(reinterpret_cast<uintptr_t>(address), key);
  }

  // The image and initial stack of the process the kernel starts itself, which loadInitialProcess
  // places outside the arena and so outside the reservation system: no record describes them. They
  // belong to that address space (written directly into its tables, with no handle), so they are
  // keyed like anonymous memory, and the entry's write bit stands in for a record's permissions.
  auto pte = findUserPte(userTables_.root, page);
  if (!pte || !pte->present() || !pte->writable()) {
    return false;
  }

  key = {reinterpret_cast<uintptr_t>(this), reinterpret_cast<uintptr_t>(address)};
  return true;
}

uintptr_t AddressSpace::reserve(uintptr_t requestedStart, size_t size, size_t alignment,
                                VmarRef &vmar) {
  auto rounded = alignUp(size, kPageSize);
  alignment = placementAlignment(alignment);
  if (!size || (rounded < size) || (requestedStart % alignment)) {
    throw InvalidParameterException();
  }

  // Created before taking the lock, since construction allocates and the address is not yet known.
  auto reservation = Vmar::create(makeShared<AddressSpace>());
  uintptr_t address;

  {
    Spinlock::Region lock(regionLock_);

    if (requestedStart) {
      // Checked before allocateAt, which rejects both this and an overlap, so the caller can
      // distinguish an address outside the arena from one that is inside but in use. Vmar::map does
      // the same.
      if ((requestedStart < regions_.start()) || (requestedStart >= regions_.limit()) ||
          (rounded > regions_.limit() - requestedStart)) {
        throw OutOfBoundsException();
      }

      // No guard page here, unlike below. This address was chosen by the caller: a loader reserves
      // where the image says, and segments the linker placed in adjacent pages have no room for a
      // gap.
      if (!regions_.allocateAt(requestedStart, rounded, reservation.get())) {
        throw AlreadyExistsException();
      }

      address = requestedStart;
    } else {
      // Leave an untouched page after each reservation, so running off the end faults instead of
      // reaching the next one. From the cursor and below the image half first; see setArena.
      address = regions_.allocate(rounded, kPageSize, alignment, reservation.get(), cursor_,
                                  automaticLimit_);
    }

    if (address) {
      reservation->attach(address, address + rounded);
    }
  }

  // Drop the reference to an unplaced reservation outside the lock. ~Vmar would not take the lock
  // in that case, but it is better not to depend on that.
  if (!address) {
    return 0;
  }

  vmar = std::move(reservation);
  return address;
}

void AddressSpace::releaseIn(Vmar &vmar, uintptr_t start, size_t size) {
  UnmappedPagesets unmapped;
  {
    Spinlock::Region lock(regionLock_);
    vmar.release(start, size, unmapped);
  }

  // After the lock: each can report its pageset unused, and drop the pageset's last reference.
  unmapped.clear_and_dispose([](PagesetMapping *entry) { delete entry; });
}

void AddressSpace::labelIn(Vmar &vmar, const char *label, size_t length, uintptr_t base) {
  if (length >= kVmarLabelLength) {
    label += length - (kVmarLabelLength - 1);
    length = kVmarLabelLength - 1;
  }

  // The label ends up in the log, so nothing in it may end a line or pass for another report.
  Spinlock::Region lock(regionLock_);
  for (size_t i = 0; i < length; ++i) {
    vmar.label_[i] = ((label[i] > ' ') && (label[i] < 0x7f)) ? label[i] : '?';
  }
  vmar.label_[length] = 0;
  vmar.labelBase_ = base;

  if (length && traceEnabled(TraceCategory::kSample)) {
    uint64_t values[] = {vmar.start_, vmar.limit_, base};
    traceRecord(TraceKind::kImage, TraceCategory::kSample, vmar.label_, 0, processId_, 0, values,
                std::size(values));
  }
}

void AddressSpace::traceImages(bool always) {
  if (!always && !traceEnabled(TraceCategory::kSample)) {
    return;
  }

  // Recorded under the lock, which keeps each reservation and its label in place. A record is an
  // append to this processor's buffer, so the lock is held for no longer than the walk.
  Spinlock::Region lock(regionLock_);
  for (const auto &span : regions_) {
    if (span.payload->label_[0]) {
      uint64_t values[] = {span.start, span.limit, span.payload->labelBase_};
      traceRecord(TraceKind::kImage, TraceCategory::kSample, span.payload->label_, 0, processId_, 0,
                  values, std::size(values));
    }
  }
}

void AddressSpace::describe(uintptr_t address, char *buffer, size_t size) {
  // Copied out under the lock and formatted after it, so the lock is not held across a formatter.
  char label[kVmarLabelLength];
  uintptr_t base = 0;
  uintptr_t start = 0;
  uintptr_t limit = 0;

  {
    Spinlock::Region lock(regionLock_);

    // The pointer is only good while the lock is held: ~Vmar takes it before removing the entry.
    auto span = regions_.find(address);
    if (span) {
      start = span->start;
      limit = span->limit;
      base = span->payload->labelBase_;
      memcpy(label, span->payload->label_, sizeof(label));
    }
  }

  if (!limit) {
    snprintf(buffer, size, " outside any reservation");
  } else if (label[0]) {
    snprintf(buffer, size, " in %s+0x%lx", label, static_cast<unsigned long>(address - base));
  } else {
    snprintf(buffer, size, " in reservation %p-%p", reinterpret_cast<void *>(start),
             reinterpret_cast<void *>(limit));
  }
}

physaddr_t AddressSpace::root() const { return userTables_.root; }

void AddressSpace::setArena(uintptr_t start, uintptr_t limit) {
  if ((start >= limit) || (limit > kUserMappingLimit)) {
    throw InvalidParameterException();
  }

  // Automatic placement keeps below the image half while it has room, and starts from a random page
  // in the lower half of that part, so at least half of it lies above the cursor and a large
  // reservation still fits there. One cursor rather than a random choice per reservation keeps a
  // process's memory together, so it needs no more page tables than packed placement would.
  auto automaticLimit =
      (limit > kUserImageStart) && (start < kUserImageStart) ? kUserImageStart : limit;
  auto cursor = start;
  auto choices = (automaticLimit - start) / 2 / kPageSize;
  if (choices && commandLineNumber("aslr", 1)) {
    uint64_t value;
    randomRead(&value, sizeof(value));
    cursor = start + (value % choices) * kPageSize;
  }

  Spinlock::Region lock(regionLock_);

  if (regions_.limit()) {
    throw InvalidOperationException();
  }

  regions_.reset(start, limit);
  cursor_ = cursor;
  automaticLimit_ = automaticLimit;
}

bool AddressSpace::touch(const void *address, size_t size, bool write) {
  if (!isUserRange(address, size)) {
    return false;
  }

  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);

    // A present page that allows the access needs nothing. A page refusing a write goes to the
    // fault path: either the process may not write it, which fault refuses, or it is copy-on-write
    // or awaiting a pager's approval, which fault resolves.
    //
    // Device memory the process mapped allows the access but can never be copied (aliasLocked), so
    // it fails here, before a call's side effects, rather than at the copy.
    //
    // Looked up under the lock, since a release frees the tables it empties.
    auto ready = false;
    auto device = false;
    {
      Spinlock::Region lock(regionLock_);
      auto pte = findUserPte(userTables_.root, page);
      ready = pte && pte->present() && pte->user() && (!write || pte->writable());
      device = ready && !isPhysicalMemory(pte->physicalAddress());
    }

    if (device) {
      return false;
    }
    if (ready) {
      continue;
    }

    // One page at a time: the lock does not recurse, and a range can cross reservations.
    //
    // A page the pager has not supplied is waited for, just as a load from it would. The exception
    // is the thread serving that pager, which would be waiting for itself; see
    // Thread::servicingPager.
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
