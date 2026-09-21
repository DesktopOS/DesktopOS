/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/handle.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <kernel/futex.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/pageset.h>
#include <kernel/range_allocator.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {

class Vmar;
typedef boost::intrusive_ptr<Vmar> VmarRef;

// One user address space: the level 4 table whose lower half belongs to a process, and the arena
// reservations are placed in. The upper half is the kernel's and is shared by every address space,
// so what this owns is the lower half and the tables that reach it.
//
// It is an object so that a handle can name it. That is what lets one process build another's
// memory without being that process, which is what a loader outside the kernel needs.
class AddressSpace : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved an address space can only check an address space's rights.
  using Rights = AddressSpaceRights;

  ObjectType type() const override { return ObjectType::kAddressSpace; }

  ~AddressSpace();

  // A fresh address space: the kernel half shared, the user half empty. The arena is empty until a
  // loader says where the image ended, so reserve fails until then.
  static AddressSpaceRef create();

  // The address space boot built, wrapped so that the system process has one like every other
  // process. It owns nothing -- those tables outlive every object -- and only the first call may
  // create it.
  static AddressSpaceRef createSystem();

  // The physical address of the level 4 table, which is what the scheduler loads into cr3.
  physaddr_t root() const;

  bool isSystem() const;

  // Mapped resident pages and page-table pages. Shared pages count in each address
  // space that maps them; these totals do not measure what terminating a process frees.
  uint64_t residentPages() const;
  uint64_t tablePages() const;

  // Of the resident pages, the ones this address space owns outright: memory it produced and the
  // copies it took, rather than a pageset's pages it is only looking at.
  //
  // This is what destroying it would actually give the machine back, which is the question a
  // resident count cannot answer -- a shared page counts in every address space that maps it, and
  // freeing one of them returns nothing.
  uint64_t privatePages() const;

  // The pages this address space produced that are now held compressed rather than as memory.
  //
  // Apart from the two above rather than inside either. A compressed page is not resident -- its
  // frame went back to the machine -- but it is still something ending the process would return,
  // so a killer ranking by private pages alone would find a process that had been compressed
  // invisible, which is a way to hide from it rather than a smaller process.
  uint64_t compressedPages() const;

  // And what those pages occupy in the store, which is a fraction of what they would as memory.
  // The number the killer ranks by, because it is what ending this would actually return.
  uint64_t compressedBytes() const;

  // The most memory of its own this address space may hold, or zero for no limit.
  //
  // Counted as private plus compressed pages, which is what ending the process would give back and
  // so the same figure Process::largest() ranks by -- a process that compressed its way under a cap
  // it is over would otherwise have found a way to hide from it.
  //
  // Enforced at fault time and only against a thread running in this address space: a fault is
  // where memory of one's own comes from, and a process over its limit is ended on the next one it
  // takes. Nothing reclaims to bring a process back under, and lowering a limit below what is
  // already held does not free anything -- it ends the process at its next fault.
  void setPageLimit(uint64_t pages);
  uint64_t pageLimit() const;

  // Whether it is over that limit now. False when there is no limit.
  bool overPageLimit() const;

  // Where the arena runs, set once. The kernel's own loader narrows it around an image it placed
  // outside the reservation system; a process built through processCreate gets the whole of the
  // lower half, because a loader in user mode places everything as reservations and so leaves
  // nothing for the arena to have to avoid.
  void setArena(uintptr_t start, uintptr_t limit);

  // Places a reservation in the arena and hands back the object that owns it. Zero, having created
  // nothing, when the arena has no room.
  //
  // A requested address of zero is the arena choosing one, which is what a program asking for
  // memory wants. Any other is a caller that has already been told where the addresses have to be:
  // a loader places an image where the image says, and an address it cannot have is refused rather
  // than answered with a different one.
  uintptr_t reserve(uintptr_t requestedStart, size_t size, VmarRef &vmar);

  // Allocates within a reservation and releases part of one. They are here rather than on Vmar
  // because the lock that orders them is here: the page fault handler has to find the reservation
  // covering an address before it can ask it anything.
  uintptr_t allocateIn(Vmar &vmar, uintptr_t requestedStart, size_t size,
                       MemoryPermissions permissions);
  uintptr_t mapIn(Vmar &vmar, uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                  MemoryCache cache, PagesetRef pageset, size_t pagesetOffset);
  bool protectIn(Vmar &vmar, uintptr_t start, size_t size, MemoryPermissions permissions);

  // Takes one page of a pageset out of one reservation's tables, wherever that reservation shows
  // it, if the entry still names that frame.
  //
  // Called from Pageset::revoke, which holds no pageset lock while it does: this takes regionLock_,
  // and regionLock_ is the outer of the two.
  // Compresses up to `wanted` pages of this address space's own memory, answering how many frames
  // that gave back. Takes regionLock_ and must not be called holding it.
  //
  // Where it starts is a cursor and not the beginning, which is what stops a sweep compressing the
  // same first pages over and over. It is a clock and not an approximation of age: there is no page
  // aging here, and services/files.md says why there cannot be until a per-page reverse map exists.
  size_t compressSome(size_t wanted);

  void revokeIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame);

  // Removes every present page of this pageset from one reservation. Mapping records stay so a
  // later access reaches the pageset and observes its permanent revoked state.
  void revokeAllIn(Vmar &vmar, const Pageset &pageset);

  // The same, leaving the page where it is and taking away the right to write to it, which is what
  // makes a page that has been written back fault again the next time anything writes to it.
  void writeProtectIn(Vmar &vmar, const Pageset &pageset, size_t offset, physaddr_t frame);
  void releaseIn(Vmar &vmar, uintptr_t start, size_t size);

  // A user word resolved for a futex: the queue it belongs to, and the kernel mapping to read it
  // through.
  //
  // Constructing one takes the region lock and holds it until it goes out of scope, which is what
  // keeps the frame behind the mapping in place. Everything that takes a page out of an address
  // space takes that lock, so a direct-map pointer into user memory means nothing without it --
  // the same contract copyIn relies on. Let it go as soon as the word has been read.
  //
  // False when the address is not a four-byte-aligned writable page that is already present.
  // Writable rather than readable, though nothing here writes the word: a futex is the contended
  // path of a lock, and a caller handing over memory it could not have changed is one whose word
  // nobody was ever going to be able to move. Present rather than produced, because producing a
  // page takes this same lock -- so the caller touches the address first and asks again if
  // reclaim took it away in between.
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

  // The same name without the word, for a waker. A page of a reservation need not be present: a key
  // says what the word is rather than where it is being kept, so a wake reaches a thread without
  // faulting in memory that reclaim or compression has taken away.
  bool futexKey(void *address, FutexKey &key);

  struct FaultResult {
    bool resolved;
    SystemCallError error;
  };

  // Backs the page containing the address, producing what a reservation promised but has not
  // handed out yet. Pager waits are permitted only for a hardware fault from user mode; a system
  // call validating a pointer asks without them so that a pager can never fault recursively on its
  // own request or staging buffers.
  FaultResult fault(void *address, bool write, bool fetch, bool allowPager = true);

  // The same for a range, and for a caller that is not a fault: a system call reaching user memory
  // through the direct map never touches it, so the fault the process would have taken has to be
  // taken on its behalf. Also the one place a write to user memory is checked against what the
  // process is allowed to write.
  bool touch(const void *address, size_t size, bool write);

  // The page granular operations, forwarded to the architecture's page table code. They are here so
  // that a caller holding an address space does not also have to carry its root around, and are
  // what a loader places an image with -- eagerly, since an image arrives as bytes to be copied.
  void allocate(void *address, size_t size, MemoryPermissions permissions);
  void free(void *address, size_t size);
  //
  // Both start over if a page of the range went away between being validated and being reached,
  // which reclaim can do at any moment and without telling this address space. copyIn throws when
  // it runs out of attempts, because every caller of it is reporting a result it has already
  // produced and has nothing useful to do with a failure.
  void copyIn(void *address, const void *source, size_t size);
  bool copyOut(void *destination, const void *address, size_t size);

private:
  friend class Vmar;

  // Writes the counters directly, so that what Process::largest() ranks is the test's and not
  // whatever the machine was doing. Declared in process/largest_test.cpp.
  friend void processLargestSelfTest();

  AddressSpace(physaddr_t root, bool owned);

  // Applied by whatever changed the tables, which is always this class or a reservation of it --
  // every caller of the page granular operations is one or the other, and that is what makes these
  // counts exhaustive rather than approximate.
  //
  // Relaxed, because several threads of one process fault at once and nothing orders anything
  // against a total. Not under regionLock_ either: a count read a moment ago is what a count is.
  void addPages(const PageTableChange &change, bool owned);
  void removePages(const PageRelease &release);

  // The above with regionLock_ already held, which is what FutexWord resolves through.
  bool futexKeyLocked(void *address, FutexKey &key);

  // A page that was a pageset's and is now a copy of its own. Nothing about how many pages are here
  // changes -- one went out as the other came in -- and what changes is which of them are ours.
  void adoptPage();

  // A page of this address space's own, given up in exchange for a block of the compressed store,
  // and the other way round. Resident and private both move, because the frame really did go back
  // to the machine and really did come from it again.
  void compressPage(size_t bytes);
  void decompressPage(size_t bytes);

  // Releases a reservation: its pages, and then its addresses. Called only by ~Vmar.
  void unreserve(Vmar &vmar);

  // Non-owning. A reservation holds a reference to this, so the payloads here are alive for as
  // long as they are in the table, and this destructor cannot run while any of them remain.
  //
  // The pointer is safe to use under the lock and only under it: Object::close deletes with
  // nothing held, but ~Vmar takes this lock before touching anything, so a reservation found here
  // cannot be torn down by whoever dropped its last reference until the finder is done.
  RangeAllocator<Vmar *> regions_;

  // Its own lock rather than Object::lock_. That one is taken by Object::waitMultiple on arbitrary
  // objects; ordering a page fault against it would order this against every object in the system.
  Spinlock regionLock_;

  physaddr_t root_;

  std::atomic<uint64_t> pageLimit_ = 0;
  std::atomic<uint64_t> resident_ = 0;
  std::atomic<uint64_t> private_ = 0;
  std::atomic<uint64_t> tables_ = 0;
  std::atomic<uint64_t> compressed_ = 0;
  std::atomic<uint64_t> compressedBytes_ = 0;

  // Where the next compressing sweep of this address space begins. Under regionLock_, like every
  // other question about where the reservations are.
  uintptr_t compressCursor_ = 0;

  // Whether the destructor releases the tables. The system address space is the one boot built and
  // is only wrapped, never owned.
  bool owned_;
};
} // namespace desktop::kernel
