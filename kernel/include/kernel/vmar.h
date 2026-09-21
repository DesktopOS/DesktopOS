/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <cstdint>
#include <kernel/address_space.h>
#include <kernel/futex.h>
#include <kernel/object.h>
#include <kernel/pageset.h>
#include <kernel/range_allocator.h>
#include <memory>
#include <vector>

namespace desktop::kernel {

// A reservation of user addresses, and what backs them.
//
// It is an object so that a handle can name it, and it holds a reference to the address space it
// reserves from: a range of addresses means nothing without the tables it is a range in, and a
// handle that outlives the process should keep those alive. The address space refers back with a
// raw pointer, which is what keeps the two from being a cycle nothing collects.
//
// Every method below runs with AddressSpace::regionLock_ held, and only the address space calls
// them. That is why there is no lock here: the fault handler has to find the reservation covering
// an address before it can ask it anything, and taking a second lock afterwards would order the
// two for no reason.
class Vmar : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a reservation can only check a reservation's rights.
  using Rights = VmarRights;

  ObjectType type() const override { return ObjectType::kVmar; }

  // What backs a span of the reservation.
  //
  // A record rather than a page table entry says what an address is, because an entry has nowhere
  // to put the pageset and the offset a pageset mapping needs, and the page fault handler needs
  // both to produce a page. An entry also does not exist until the page does, which is the state
  // this is here to describe.
  //
  // Local memory, a window onto a pageset, and local memory a pageset is standing in for. The last
  // is what vmarAlloc leaves behind over a pageset mapping: the addresses are the process's own
  // memory and say so, and the pageset's pages are what they show until each one is written to,
  // which is where the copy that makes them local is taken.
  enum class Kind { kAnonymous, kPageset, kCopyOnWrite };

  struct Mapping {
    Kind kind;

    // The current way the addresses may be reached, and the immutable ceiling established when
    // the mapping was created. vmarProtect changes the first but may never exceed the second.
    MemoryPermissions permissions;
    MemoryPermissions maximumPermissions;
    MemoryCache cache;

    // The pageset this span shows, and a reference rather than a pointer: nothing else keeps a
    // pageset alive once the handle it was created with is closed, and the pages have to outlive
    // every mapping of them. Null for anonymous memory. A copy-on-write span holds one for as long
    // as it has a page left to copy, and goes on holding it afterwards, which costs nothing.
    PagesetRef pageset;

    // Where in the pageset the span begins, given as the offset address zero would name rather than
    // the offset its first page does. The offset of a page is then base plus the page, which is the
    // same expression wherever in the span the page is.
    //
    // It has to be stated that way round. The range allocator joins neighbouring spans that compare
    // equal, and two spans that continue one another have the same base and should join, while two
    // that show the same part of a pageset at two adjacent addresses have different bases and must
    // not -- which is exactly backwards if the offset of the span's own first page is what is
    // stored. It wraps for a mapping placed above the offset it shows, which is why it is unsigned
    // and why the sum below wraps back.
    uintptr_t base;

    // Compared rather than inspected: the range allocator joins neighbouring spans that back
    // their addresses the same way, and this is what "the same way" means.
    bool operator==(const Mapping &other) const = default;
  };

  ~Vmar();

  uintptr_t start() const;
  uintptr_t limit() const;

  // The address space this reserves from. A reference rather than a pointer because it is held,
  // and so can never have gone away.
  AddressSpace &space() const;

private:
  friend class AddressSpace;

  struct FaultAnswer {
    enum class Kind { kResolved, kRejected, kWait } kind;
    PagerRequestRef request;
    SystemCallError error = SystemCallError::kAccess;
  };

  // One span of a range being made local, and what it will say. Worked out before any of it is
  // written, because a range that has to be refused has to be refused with the region as it was
  // found.
  struct Local {
    uintptr_t start;
    uintptr_t limit;
    Mapping mapping;
  };

  explicit Vmar(AddressSpaceRef space);

  // Unplaced. AddressSpace::reserve builds one before it knows where it goes, so that finding the
  // addresses and taking ownership of what will hold them are not two things that can half happen.
  static VmarRef create(AddressSpaceRef space);
  void attach(uintptr_t start, uintptr_t limit);

  uintptr_t allocate(uintptr_t requestedStart, size_t size, MemoryPermissions permissions);

  // Makes every address of a range local memory: the read-only pageset spans it runs through become
  // copy-on-write spans of the same pages, and everything else becomes anonymous. Anything in the
  // way that cannot become local memory refuses the range, before any of it has changed.
  //
  // No page is copied and no entry is touched. A read-only entry over a pageset page is already
  // what a copy-on-write page looks like before its copy, and fault is where one costs anything.
  void privatise(uintptr_t start, size_t size, const Mapping &anonymous);

  // Maps every page after `from` that this mapping covers and the pageset already has, up to the
  // end of `span` and to kMapAhead pages.
  //
  // A fault that asked a pager for a run comes back with the whole run present, and without this
  // the program would take another fifteen traps to look at it. Nothing is produced here: the
  // pageset is asked without being allowed to wait, so the first page it does not have ends the run
  // -- and what follows that page is what the next fault will ask the pager for.
  void mapAhead(const Vmar::Mapping &record, uintptr_t from, uintptr_t limit);

  // Compresses up to `wanted` pages of this reservation's own memory, answering how many frames
  // that gave back. `cursor` is where to start and where the walk left off, so that a reservation
  // swept twice does not compress its first pages over and over and keep the rest.
  //
  // Only pages this address space owns: a span of anonymous memory, and the pages of a
  // copy-on-write span that have been copied. A window onto a pageset shows memory that is not
  // this reservation's, and Pageset::compressSome is what compresses that.
  size_t compressSome(size_t wanted, uintptr_t &cursor, size_t &looked);

  // How many pages one detach covers before the run is invalidated and read.
  //
  // The invalidation is an interprocessor interrupt on x86-64 that busy-waits for every processor
  // to answer, so a run of one would pay that for every page. What bounds it the other way is that
  // this whole walk holds the address space's region lock at dispatch level: eight pages is one
  // interrupt and about eighty microseconds of a processor, and what waits on it is the threads of
  // the process being swept rather than the machine.
  static constexpr size_t kCompressRun = 8;

  // How far. Long enough to cover a fault's run, which is what makes the pair of them one trap per
  // run rather than one per page.
  static constexpr size_t kMapAhead = 16;

  // Shows a window onto a pageset at these addresses. Like allocate, it produces no page: it says
  // where the pageset's pages appear, and the first touch of one is what fetches it.
  uintptr_t map(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                MemoryCache cache, PagesetRef pageset, size_t pagesetOffset);

  // The name of the futex queue the word at `address` belongs to. False when this reservation does
  // not cover the address or does not let the process write it.
  //
  // A window onto a pageset is named by the pageset and the offset, which is what makes every
  // mapping of one word reach one queue. Everything else is this address space's own memory, which
  // no other address space can reach, and is named by the address it is at. A copy-on-write span
  // counts as its own: only a page that has been copied can be written, and only a writable word
  // is ever named here.
  bool futexKey(uintptr_t address, FutexKey &key) const;

  // Takes one page of a pageset out of this reservation's tables, wherever it shows it. Runs with
  // AddressSpace::regionLock_ held, like everything else here.
  //
  // Every span of the reservation is walked rather than one looked up, because a pageset offset
  // says nothing about where a reservation put it -- and a reservation may show the same offset at
  // more than one address, which is what an alias is.
  void revoke(const Pageset &pageset, size_t offset, physaddr_t frame);

  void revokeAll(const Pageset &pageset);

  // The same walk, making every entry that names that frame read-only rather than removing it.
  void writeProtect(const Pageset &pageset, size_t offset, physaddr_t frame);

  // Changes the current permissions over a fully mapped range without exceeding any mapping's
  // original ceiling. False when a hole is present. Every check and allocation happens before the
  // mapping records or page table entries change.
  bool protect(uintptr_t start, size_t size, MemoryPermissions permissions);

  void release(uintptr_t start, size_t size);
  void releaseAll();

  // Says that this reservation has a window onto a pageset, once per pageset however many spans of
  // it there are. Called from map(), which is to say with regionLock_ held.
  void rememberMapping(const PagesetRef &pageset);

  // What this reservation maps, which is the pageset's reverse map seen from the other end. Held
  // here so that the entries go when the reservation does, which is what keeps a pageset from
  // walking one that is not there any more.
  std::vector<std::unique_ptr<PagesetMapping>> mapped_;

  // Takes down the pages of one span, or the part of it inside a range. Which is all a span-at-a-
  // time matter and not a range-at-a-time one: whether the pages go with the mapping depends on
  // what the mapping is, and a range can run across several kinds.
  void unmap(const Mapping &mapping, uintptr_t start, size_t size);

  // Backs the page, unless nothing here claims it or what does forbids the access.
  FaultAnswer fault(uintptr_t page, bool write, bool fetch, bool allowPager);

  RangeAllocator<Mapping> mappings_;
  AddressSpaceRef space_;
  uintptr_t start_;
  uintptr_t limit_;
};
} // namespace desktop::kernel
