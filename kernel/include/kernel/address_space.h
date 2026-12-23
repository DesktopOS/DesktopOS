/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <atomic>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/system/vmar.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <kernel/account.h>
#include <kernel/futex.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/pageset.h>
#include <kernel/range_allocator.h>
#include <kernel/spinlock.h>
#include <kernel/user_tables.h>

namespace desktop::kernel {

class Vmar;
typedef boost::intrusive_ptr<Vmar> VmarRef;

// Where a band puts a process in the order memory is taken, from zero, taken first, to
// kBandRanks - 1. A process no source ranks comes between the background and visible bands: it is
// a service or a helper whose use the services that rank cannot see. See
// kernel/memory/memory.md#process-bands.
constexpr unsigned bandRank(ProcessBand band) {
  switch (band) {
  case ProcessBand::kLongHidden:
    return 0;
  case ProcessBand::kBackground:
    return 1;
  case ProcessBand::kVisible:
    return 3;
  case ProcessBand::kFocused:
    return 4;
  default:
    return 2;
  }
}

constexpr unsigned kBandRanks = 5;

// What a span table's nodes are charged to: the account of the address space it belongs to, as the
// kernel memory it makes the kernel hold. No account, for the system address space, charges
// nothing. See RangeAllocator.
struct SpanCharge {
  MemoryAccount *account = nullptr;
  KernelCharge charge;

  bool take(size_t bytes) { return charge.take(account, bytes); }
  void give(size_t bytes) {
    if (account) {
      charge.shrink(bytes);
    }
  }
};

// A user address space: the top-level table whose lower half belongs to a process, and the arena
// that reservations are placed in. The upper half is the kernel's and is shared, so this owns the
// lower half and the tables beneath it.
//
// It is an object so a handle can refer to it, which lets one process build another's memory, as a
// user-mode loader needs to.
class AddressSpace : public Object {
public:
  // Rights a handle to an address space can carry. HandleTable::lookup reads the type from here.
  using Rights = AddressSpaceRights;

  ObjectType type() const override { return ObjectType::kAddressSpace; }

  ~AddressSpace();

  // A new address space with the kernel half shared and the user half empty, for the process with
  // this ID. The arena is empty until a loader sets it, so reserve fails until then.
  static AddressSpaceRef create(uint64_t processId);

  // Wraps the address space boot built, so the system process has one like every other process. It
  // owns nothing (those tables outlive every object) and only the first call may create it.
  static AddressSpaceRef createSystem();

  // A guest's physical memory: tables the processor translates through a second time while it runs
  // the guest, with nothing of the kernel's in them. `whole` receives its one reservation, which
  // covers every address from zero. What its mappings hold, and its tables, are charged to
  // `account`, the process that runs the guest. See kernel/guests.md#memory.
  static AddressSpaceRef createGuest(MemoryAccountRef account, VmarRef &whole);

  // Whether this is a guest's memory. No processor loads it as its own address space, so the
  // addresses in it are never ones a pointer could hold.
  bool isGuest() const { return guest_; }

  // A guest's memory: records that one of its processors is entering it (Vcpu::enterGuest) at
  // `now`, in microseconds of the monotonic clock. Every entry calls it, from each of the guest's
  // processors, so it writes only when the time has moved on by kGuestEnteredStep.
  void enteringGuest(uint64_t now) {
    if (now - guestEntered_.load(std::memory_order_relaxed) >= kGuestEnteredStep) {
      guestEntered_.store(now, std::memory_order_relaxed);
    }
  }

  // When one of a guest's processors last entered it, to within kGuestEnteredStep, in microseconds
  // of the monotonic clock. Zero if none has.
  uint64_t guestEntered() const { return guestEntered_.load(std::memory_order_relaxed); }
  static constexpr uint64_t kGuestEnteredStep = 100000;

  // Records that a thread of the process stopped running at `now`, in microseconds of the
  // monotonic clock: each switch away from one of them calls it, so it writes only when the time
  // has moved on by kRanStep.
  void ran(uint64_t now) {
    if (now - lastRan_.load(std::memory_order_relaxed) >= kRanStep) {
      lastRan_.store(now, std::memory_order_relaxed);
    }
  }

  // When a thread of the process last stopped running, to within kRanStep, in microseconds of the
  // monotonic clock, or zero if none has. A thread running now is not counted until it stops, and
  // nothing but the process's own threads changes its private memory, so a process that has not run
  // since a time has touched none of its private pages since then.
  uint64_t lastRan() const { return lastRan_.load(std::memory_order_relaxed); }
  static constexpr uint64_t kRanStep = 100000;

  // Whether a thread of the process may have run since `when`, one running now included. If not,
  // the process has used no page since then either.
  bool ranSince(uint64_t when) const;

  // Each source's band for the process (processSetBand), and the highest of them, kNone if no
  // source gave one. Kept here rather than on the process so that a pageset's mappings, which reach
  // address spaces, can be ranked too.
  void setBand(ProcessBandSource source, ProcessBand band) {
    bands_[static_cast<unsigned>(source)].store(band, std::memory_order_relaxed);
  }

  ProcessBand band() const {
    auto highest = ProcessBand::kNone;
    for (const auto &band : bands_) {
      highest = std::max(highest, band.load(std::memory_order_relaxed));
    }
    return highest;
  }

  // Physical address of the top-level table.
  physaddr_t root() const;

  // The same with its tag, for loading it and for invalidating what processors have cached of it.
  UserTables &tables() { return userTables_; }

  // The process this address space belongs to, zero for the system process's.
  uint64_t processId() const { return processId_; }

  // Records every labelled reservation as an image in the trace's sample category, so the host can
  // name the addresses samples find in them. Labelling one records it too while the category is on.
  // Only while it is, unless `always`: a reader draining samples after switching the category off
  // still needs them named. See library/trace.md#sampling.
  void traceImages(bool always = false);

  bool isSystem() const;

  // Mapped resident pages and page-table pages. Shared pages count in each address
  // space that maps them; these totals do not measure what terminating a process frees.
  uint64_t residentPages() const;
  uint64_t tablePages() const;

  // Resident pages this address space owns: memory it produced and copies it took, excluding
  // pageset pages it only maps. Unlike the resident count, this is what destroying it would free.
  uint64_t privatePages() const;

  // Pages this address space produced that are now compressed.
  //
  // Counted separately from the two above. A compressed page is not resident (its frame was freed)
  // but ending the process would still free it, so ranking by private pages alone would let a
  // process hide from the out-of-memory killer by being compressed.
  uint64_t compressedPages() const;

  // Bytes those pages occupy in the compressed store. This is what the killer ranks by, since it is
  // what ending the process would free.
  uint64_t compressedBytes() const;

  // Pages this address space has lazily freed (vmarLazyFree) and the kernel has not yet taken. They
  // are still mapped and still hold their contents, but are counted in neither the resident nor the
  // private pages, nor anything owned: they are the kernel's to take whenever it needs memory, and
  // the program's again only when it writes one. See "Lazily freed memory" in
  // kernel/memory/memory.md.
  uint64_t lazyPages() const;

  // What this address space's process pays for beyond its own pages: the pagesets charged to it.
  // Null for the system address space, whose pagesets are the kernel's.
  MemoryAccount *account() const { return account_.get(); }

  // Pages this address space is answerable for: private, compressed and page-table pages, and the
  // resident and compressed pages of pagesets charged to its account. Ending the process frees all
  // of them, except pagesets someone else still maps, whose charge then moves to that mapper. This
  // is what the limit below counts.
  uint64_t ownedPages() const;

  // The maximum memory this address space may own, or zero for no limit.
  //
  // Counted as ownedPages(), so compression cannot be used to get under the limit, and neither can
  // keeping memory in a pageset.
  //
  // Enforced at fault time, and only for threads running in this address space or a guest it pays
  // for: faults are where owned memory comes from, so a process over its limit is ended at its next
  // fault. Nothing reclaims to bring a process under its limit, and lowering the limit below
  // current usage frees nothing; the process is ended at its next fault.
  void setPageLimit(uint64_t pages);
  uint64_t pageLimit() const;

  // Whether usage is currently over the limit. False if there is no limit.
  bool overPageLimit() const;

  // Sets the arena, once. The kernel's own loader narrows it around an image placed outside the
  // reservation system; processes built through processCreate get the whole lower half above
  // kUserArenaStart, since a user-mode loader places everything as reservations.
  //
  // Also chooses where automatic placement starts: a random page in the lower half of the part of
  // the arena below kUserImageStart, or the arena's start with the boot option aslr=0.
  void setArena(uintptr_t start, uintptr_t limit);

  // Places a reservation in the arena and returns the object that owns it, or zero (creating
  // nothing) if there is no room.
  //
  // A requested address of zero lets the arena choose: the lowest hole at or above the cursor
  // setArena chose and below kUserImageStart, then the lowest below kUserImageStart, then the
  // lowest anywhere. Any other address is required, as when a loader places an image at the address
  // it chose, and is refused if unavailable rather than moved. `alignment` is zero for a page, or a
  // power of two no smaller than one, which the address must be a multiple of.
  uintptr_t reserve(uintptr_t requestedStart, size_t size, size_t alignment, VmarRef &vmar);

  // Allocate, map, protect and decommit within a reservation, and release part of one. These live
  // here rather than on Vmar because the lock that orders them is here: the page fault handler must
  // find the reservation covering an address before it can ask it anything.
  uintptr_t allocateIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                       MemoryPermissions permissions, MemoryPermissions maximumPermissions,
                       size_t alignment, uint32_t options);
  uintptr_t mapIn(Vmar &vmar, uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                  MemoryPermissions maximumPermissions, MemoryCache cache, PagesetRef pageset,
                  size_t pagesetOffset, bool image);
  bool protectIn(Vmar &vmar, uintptr_t start, size_t size, MemoryPermissions permissions);
  bool decommitIn(Vmar &vmar, uintptr_t start, size_t size);
  bool lazyFreeIn(Vmar &vmar, uintptr_t start, size_t size);

  // Frees up to `wanted` of this address space's lazily freed pages and returns how many. Takes
  // regionLock_ a batch at a time, so must not be called with it held. Resumes from a cursor, like
  // compressSome, so a sweep wanting less than all of them does not keep walking the same first
  // pages. See "Lazily freed memory" in kernel/memory/memory.md.
  size_t dropLazy(size_t wanted);

  // Compresses up to `wanted` pages of this address space's own memory and returns how many frames
  // were freed, examining at most `budget` entries and taking what it examined from it. `now` is
  // the time of the sweep, in microseconds of the monotonic clock. Takes regionLock_ a run at a
  // time (Vmar::kCompressRun), so must not be called with it held. Only the sweep calls it.
  //
  // Resumes from a cursor so a sweep does not keep compressing the same first pages, and returns
  // where a walk ends, whatever is still wanted. `take` says whether pages in use may go. A page
  // that did not compress is passed over until every kRetryWalks walk. See
  // kernel/memory/compression.md.
  size_t compressSome(size_t wanted, size_t &budget, uint64_t now, Take take);

  // Whether a page that Take::kUnused finds unused has been so for `rest` microseconds: the last
  // walk to clear the records of use ended that long before `now`, or none has, in which case the
  // page has not been used since it was mapped.
  bool rested(uint64_t now, uint64_t rest) const {
    return !walkEnded_ || (now - walkEnded_ >= rest);
  }

  // Whether compressSome would find nothing to take: its last whole walk of this address space took
  // nothing and found nothing in use, and the process has not run since that walk began (`ran`, as
  // lastRan gives it, or `now` for a process running now).
  //
  // lastRan may be up to kRanStep earlier than the last switch, so a process counts as having run
  // since unless it stopped that long before the walk.
  bool spent(uint64_t ran) const { return spentSince_ && (ran + kRanStep <= spentSince_); }

  // Walks of an address space between tries of the pages that did not compress.
  static constexpr uint32_t kRetryWalks = 8;

  // Unmaps one pageset page from one reservation, wherever the reservation shows it, if the entry
  // still refers to `frame`. Called from Pageset::revoke with no pageset lock held; this takes
  // regionLock_, the outer of the two.
  void revokeIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame);

  // revokeIn for a run of pages (Vmar::revokeRun).
  void revokeRunIn(Vmar &vmar, const Pageset &pageset, size_t offset, const physaddr_t *frames,
                   size_t count);

  // Removes every present page of this pageset from one reservation. The mapping records stay, so a
  // later access reaches the pageset and sees that it is revoked.
  void revokeAllIn(Vmar &vmar, const Pageset &pageset);

  // Clears the records that this address space used a run of a pageset's pages, and returns those
  // that had one (Vmar::takeAccesses).
  uint64_t takeAccessesIn(Vmar &vmar, const Pageset &pageset, size_t offset,
                          const physaddr_t *frames, size_t count);

  // Like revokeIn, but leaves the page mapped read-only, so a written-back page faults on its next
  // write.
  void writeProtectIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame);
  void releaseIn(Vmar &vmar, uintptr_t start, size_t size);

  // Names a reservation for fault reports: `label` is what it holds, and `base` the address that
  // thing's own addresses are relative to. A loader passes an object's name and load bias, so an
  // address in it is reported as an offset a symbolizer can read against the object's debug file.
  // Only the last kVmarLabelLength - 1 bytes of a longer label are kept, since the end of a name
  // is the part that identifies it.
  void labelIn(Vmar &vmar, const char *label, size_t length, uintptr_t base);

  // Where an address falls, for a fault report: " in <label>+0x<offset>" in a labelled reservation,
  // " in reservation <start>-<limit>" in an unlabelled one, and " outside any reservation"
  // otherwise. Takes regionLock_, so must not be called with it held; allocates nothing, so the
  // fault handlers can call it.
  void describe(uintptr_t address, char *buffer, size_t size);

  // A user word resolved for a futex: its queue key, and a kernel pointer to read it through.
  //
  // Construction takes the region lock and holds it until destruction, which keeps the frame behind
  // the pointer in place. Everything that unmaps pages takes that lock, so a direct map pointer
  // into user memory is only valid while holding it (the same contract copyIn relies on). Release
  // it as soon as the word has been read.
  //
  // False if the address is not a 4-byte aligned word in a present page the process could read, in
  // memory the direct map reaches (see aliasLocked). Readable is enough: a wait never writes the
  // word, and a read-only mapping of a page another process writes is keyed as the writer's is
  // (kernel/memory/memory.md#futex-keys). Present rather than produced, because producing a page
  // takes this same lock; the caller touches the address first and retries if reclaim removed the
  // page in between.
  class FutexWord : private boost::noncopyable {
  public:
    FutexWord(AddressSpace &space, void *address);

    explicit operator bool() const { return value_; }
    const FutexKey &key() const { return key_; }
    const int *value() const { return value_; }

  private:
    Spinlock::Region lock_;
    FutexKey key_ = {};
    const int *value_ = nullptr;
  };

  // The key without the word, for a waker. The page need not be present: a key identifies the word,
  // not where it is stored, so a wake does not fault in memory that reclaim or compression removed.
  bool futexKey(void *address, FutexKey &key);

  struct FaultResult {
    bool resolved;
    SystemCallError error;
  };

  // Backs the page containing the address, producing what a reservation promised but has not yet
  // provided. Pager waits are only allowed for hardware faults from user mode; a system call
  // validating a pointer disallows them so a pager can never fault recursively on its own request
  // or staging buffers.
  FaultResult fault(void *address, bool write, bool fetch, bool allowPager = true);

  // Produces every page of a range for an access the process could make, taking the faults its own
  // access would have taken: false if the range leaves the user half or the process may not make
  // the access. The answer can be stale by the time it is used, so copyIn and copyOut check again.
  bool touch(const void *address, size_t size, bool write);

  // Maps zeroed pages over a range, for the kernel's loader placing an image and stack eagerly. A
  // page already mapped is kept. `contents`, if any, is written at `address` whatever
  // `permissions` allow, which only the kernel filling pages it has just mapped may do.
  void allocate(void *address, size_t size, MemoryPermissions permissions,
                const void *contents = nullptr, size_t contentsSize = 0);
  void free(void *address, size_t size);

  // How a system call writes and reads its caller's memory. Each takes any pointer the call was
  // given, and checks it as it copies: the range must lie in the user half, and
  // every page must be one the process itself could store to (copyIn) or load from (copyOut) and
  // memory the direct map reaches. A page the process could reach after a fault is produced as its
  // own access would produce it, copying a copy-on-write page or asking a pager. See
  // kernel/memory/memory.md#user-memory.
  //
  // The checks are made with regionLock_ held for the copy, so nothing that changes the mapping
  // in between can make them stale. Checking a pointer earlier with isWritable only orders the
  // failure before a call's side effects.
  //
  // copyIn throws AccessViolationException where copyOut returns false, since copyIn's callers
  // mostly report a result already produced and have nothing to undo.
  void copyIn(void *address, const void *source, size_t size);
  bool copyOut(void *destination, const void *address, size_t size);

  // Stores a 64-bit value with one aligned store, which another thread reading it sees whole, under
  // copyIn's checks. False if the address is not aligned or the process could not store there.
  bool store(uint64_t *address, uint64_t value);

  // cacheWriteback and cacheInvalidate: writebackDataCache or invalidateDataCache over a range of
  // this address space, which must be the one loaded, by the process's own addresses. Each page is
  // produced as a read would produce it and held in place by regionLock_ while its lines are
  // maintained, so another thread unmapping the range cannot make the kernel fault. Unlike a copy,
  // this reaches device memory. False at the first page the process could not read, with the pages
  // before it done.
  bool maintainDataCache(const void *address, size_t size, bool invalidate);

  // Another process's view of this address space, for processReadMemory and processWriteMemory.
  // Each copies up to `size` bytes and returns how many it did, stopping at the first page the
  // access cannot reach. Pages are produced as the process's own access would, except that a pager
  // is asked for one, and waited for, only if `askPager`. Writing reaches pages the process may
  // write and, through a private copy, pages of copy-on-write spans it may not; see
  // Vmar::makePrivate. Neither may be called with regionLock_ held.
  //
  // Writing stops at a page mapped executable unless `executableAllowed`, setting `refused`: the
  // caller decides that from whether the writer may make executable memory itself.
  size_t readMemory(uintptr_t address, void *buffer, size_t size, bool askPager);
  size_t writeMemory(uintptr_t address, const void *buffer, size_t size, bool executableAllowed,
                     bool askPager, bool &refused);

  // Fills `entries` with the labelled reservations ending above `after`, in address order, and
  // returns how many. See processRegions.
  size_t regions(uintptr_t after, desktop::RegionEntry *entries, size_t count);

private:
  friend class Vmar;

  // Writes the counters directly, so Process::largest() ranks the test's values rather than the
  // machine's. Declared in process/largest_test.cpp.
  friend void processLargestSelfTest();

  AddressSpace(physaddr_t root, bool owned, bool guest = false);

  // Called by whatever changed the tables, which is always this class or one of its reservations,
  // so the counts are exact.
  //
  // Relaxed and not under regionLock_: several threads can fault at once, and nothing needs
  // ordering against a total.
  void addPages(const PageTableChange &change, bool owned);
  void removePages(const PageRelease &release);

  // futexKey with regionLock_ already held, used by FutexWord.
  bool futexKeyLocked(void *address, FutexKey &key);

  // What the kernel asks of a user page it reaches through the direct map. The direct map is
  // writable whatever the user entry allows, so these are the only permission checks such an
  // access gets.
  enum class Reach : uint8_t {
    // A load the process could make: the entry is present and the process's.
    kRead,

    // A store the process could make: also writable. A copy-on-write page, or a file cache page
    // awaiting write approval, is not until a fault has copied or approved it.
    kWrite,

    // Any page kRead allows, whatever its protection: the kernel filling pages it has just mapped
    // (allocate), or a debugger writing a page it made private (writeMemory).
    kPlace,
  };

  // The direct map's alias of the byte at `address` if its page allows `reach`, or null. Null too
  // outside the user half, and for a page the direct map does not cover: a process can map device
  // memory, and an alias of it would be unmapped, or not the device. Valid while regionLock_ is
  // held.
  void *aliasLocked(const void *address, Reach reach);

  // Calls `use(alias, offset, length)` for each page's part of a user range, `offset` bytes into
  // the range, with regionLock_ held. Every page is checked against `reach` before `use` sees any,
  // so false means it saw none.
  template <typename Use>
  bool eachAliasLocked(const void *address, size_t size, Reach reach, Use use);

  // eachAliasLocked with the lock taken here, producing the pages the process could reach after a
  // fault and trying again. False if the range is not one the process could reach for `reach`.
  // How copyIn and copyOut reach user memory.
  template <typename Use>
  bool throughAliases(const void *address, size_t size, Reach reach, Use use);

  // A pageset page was replaced by a private copy. The page count is unchanged; only ownership
  // changes.
  void adoptPage();

  // An owned page was exchanged for a compressed block, or back. Both resident and private counts
  // change, since the frame was actually freed or allocated.
  void compressPage(size_t bytes);
  void decompressPage(size_t bytes);

  // Pages were lazily freed (`lazy` of them, from lazyFreeUserPages, which also reports the
  // compressed pages it freed outright), or one was taken back by a write. A lazily freed page
  // leaves the resident and private counts, and returns to both when taken back.
  void lazyFreed(const PageRelease &release);
  void tookBackLazyPage();

  // Releases a reservation's pages and then its addresses. Called only by ~Vmar.
  void unreserve(Vmar &vmar);

  // Non-owning. Each reservation holds a reference to this address space, so entries stay alive
  // while they are in the table and this destructor cannot run while any remain.
  //
  // A pointer is only safe to use under the lock: Object::close deletes with nothing held, but
  // ~Vmar takes this lock first, so a reservation found here cannot be destroyed until the finder
  // is done.
  RangeAllocator<Vmar *, SpanCharge> regions_;

  // Where automatic placement starts, and the end of the part of the arena it keeps to while that
  // has room. Set with the arena.
  uintptr_t cursor_ = 0;
  uintptr_t automaticLimit_ = 0;

  // Separate from Object::lock_, which Object::waitMultiple takes on arbitrary objects; ordering
  // page faults against it would order this against every object.
  //
  // Also what keeps the page tables below the root in place: a release frees the tables it
  // empties (freeUserTables), so any walk of them, findUserPte included, holds this lock. The one
  // that does not is x86_64's monitorByte, with interrupts off on a processor that has the tables
  // loaded, which a release waits for.
  Spinlock regionLock_{"address space regions"};

  UserTables userTables_;
  uint64_t processId_ = 0;

  std::atomic<uint64_t> pageLimit_ = 0;
  std::atomic<uint64_t> resident_ = 0;
  std::atomic<uint64_t> private_ = 0;
  std::atomic<uint64_t> tables_ = 0;
  std::atomic<uint64_t> compressed_ = 0;
  std::atomic<uint64_t> compressedBytes_ = 0;
  std::atomic<uint64_t> lazy_ = 0;

  // Where the next compression sweep starts, and the next walk for lazily freed pages. Protected by
  // regionLock_.
  uintptr_t compressCursor_ = 0;
  uintptr_t lazyCursor_ = 0;

  // The compression sweep's walks of this address space, each from the lowest address to the
  // highest: when the one in progress started, how many pages it took, how many it left that a
  // later one may take, how many walks have ended and when the last did, and when the last one that
  // took nothing started (see spent). Only the sweep uses them.
  uint64_t walkStarted_ = 0;
  uint64_t walkEnded_ = 0;
  uint64_t walkTaken_ = 0;
  size_t walkLeft_ = 0;
  uint32_t walks_ = 0;
  uint64_t spentSince_ = 0;

  // See lastRan and band.
  std::atomic<uint64_t> lastRan_{0};
  std::atomic<ProcessBand> bands_[kProcessBandSourceCount] = {};

  // Whether the destructor frees the tables. The system address space only wraps boot's tables.
  bool owned_;

  // See isGuest. Set by createGuest, with the charge for the guest's tables, which no process's
  // table pages include. The charge changes with regionLock_ held.
  bool guest_ = false;
  KernelCharge tableCharge_;

  // See guestEntered.
  std::atomic<uint64_t> guestEntered_{0};

  // Set once by create() and never changed, so readers need no lock.
  MemoryAccountRef account_;
};
} // namespace desktop::kernel
