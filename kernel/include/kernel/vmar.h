/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// A reservation of user addresses and what backs them.
//
// An object so a handle can refer to it. It holds a reference to its address space, since addresses
// mean nothing without the tables, and a handle outliving the process should keep them alive. The
// address space refers back with a raw pointer to avoid a reference cycle.
//
// Every method runs with AddressSpace::regionLock_ held and is only called by the address space, so
// there is no lock here: the fault handler must find the covering reservation before calling it,
// and a second lock would only add ordering.
class Vmar : public Object {
public:
  // Rights a handle to a reservation can carry. HandleTable::lookup reads the type from here.
  using Rights = VmarRights;

  ObjectType type() const override { return ObjectType::kVmar; }

  // What backs a span of the reservation.
  //
  // A record rather than a page table entry, since an entry has no room for the pageset and offset
  // the fault handler needs to produce a page, and does not exist until the page does.
  //
  // Anonymous memory, a pageset mapping, or anonymous memory backed by a pageset until written. The
  // last is what vmarAlloc leaves over a pageset mapping: the addresses are the process's own,
  // showing the pageset's pages until each is written, at which point it is copied.
  enum class Kind { kAnonymous, kPageset, kCopyOnWrite };

  struct Mapping {
    Kind kind;

    // Current permissions, and the ceiling fixed when the mapping was created. vmarProtect changes
    // the first but can never exceed the second. A pageset mapping's ceiling is the one it was
    // mapped with; anonymous memory's adds execute to the one it was allocated with, unless that
    // was kNoAccess.
    MemoryPermissions permissions;
    MemoryPermissions maximumPermissions;
    MemoryCache cache;

    // The pageset this span shows. A reference because nothing else keeps a pageset alive once its
    // creating handle is closed, and its pages must outlive every mapping. Null for anonymous
    // memory. A copy-on-write span keeps it even after every page has been copied, which costs
    // nothing.
    PagesetRef pageset;

    // Offset into the pageset corresponding to address zero, rather than to the span's first page.
    // A page's offset is then base plus its address, anywhere in the span.
    //
    // It must be stored this way because the range allocator merges adjacent spans that compare
    // equal: two spans that continue each other have the same base and should merge, while two
    // showing the same part of a pageset at adjacent addresses have different bases and must not.
    // Storing the first page's offset would get this backwards. It wraps for a mapping placed above
    // the offset it shows, which is why it is unsigned and the sum wraps back.
    uintptr_t base;

    // Whether the span shows part of a program's image (kVmarImage), whose pageset nothing may map
    // writable meanwhile. A copy-on-write span made over one keeps it, since it shows the same
    // pages until each is written.
    bool image = false;

    // The range allocator merges adjacent spans that compare equal.
    bool operator==(const Mapping &other) const = default;
  };

  ~Vmar();

  uintptr_t start() const;
  uintptr_t limit() const;

  // The address space this reserves from. A reference because this object holds it, so it cannot
  // have gone away.
  AddressSpace &space() const;

private:
  friend class AddressSpace;

  struct FaultAnswer {
    enum class Kind {
      kResolved,
      kRejected,

      // `request` has to be answered first, for the page at `offset` of its pageset.
      kWait,

      // The block at `offset` of `pageset` is to be produced first, with no lock held.
      kBlock
    } kind;
    PagerRequestRef request;
    SystemCallError error = SystemCallError::kFault;
    PagesetRef pageset;
    size_t offset = 0;
  };

  // One span of a range being made local, and its new record. Computed before anything is written,
  // so a refused range is refused with the region unchanged.
  struct Local {
    uintptr_t start;
    uintptr_t limit;
    Mapping mapping;
  };

  explicit Vmar(AddressSpaceRef space);

  // Creates an unplaced reservation. AddressSpace::reserve creates one before choosing its address,
  // so finding the addresses and taking ownership cannot half happen.
  static VmarRef create(AddressSpaceRef space);
  void attach(uintptr_t start, uintptr_t limit);

  // Allocates anonymous memory. `options` are vmarAlloc's. With kVmarReplace, whatever was in the
  // range is released in the same step, and any pageset it stops showing moves to `unmapped`, as
  // release() does.
  uintptr_t allocate(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                     MemoryPermissions maximumPermissions, size_t alignment, uint32_t options,
                     UnmappedPagesets &unmapped);

  // Replaces everything in a range with `anonymous`, releasing what was there in the same step.
  void overwrite(uintptr_t start, size_t size, const Mapping &anonymous,
                 UnmappedPagesets &unmapped);

  // Makes a whole range local memory: read-only pageset spans in it become copy-on-write spans of
  // the same pages, and everything else becomes anonymous. Anything that cannot become local memory
  // refuses the whole range, before anything changes.
  //
  // No page is copied and no entry changes. A read-only entry for a pageset page already looks like
  // an unwritten copy-on-write page; fault() takes the copy.
  void privatise(uintptr_t start, size_t size, const Mapping &anonymous);

  // Maps the pages after `from` that this mapping covers and the pageset already has, up to the end
  // of `span` and at most `pages` pages: kMapAhead, or for an image mapping the window its faults
  // ask for (Pageset::kImageFaultWindow).
  //
  // A fault that asked a pager for a run gets the whole run back, and without this the program
  // would take fifteen more traps to reach it. The pager is not asked here: the pageset is asked
  // without waiting, so the first missing page ends the run, and that is what the next fault asks
  // the pager for. A compressed page ends it too, rather than being expanded for a fault in front
  // of it (see Pageset::faultAhead). A zero-filled pageset's claimed pages are produced, as a fault
  // on them would be.
  //
  // In a copy-on-write span, only pages with no entry at all are mapped, and read-only, as a read
  // fault maps them: an entry there may be the reservation's own copy.
  void mapAhead(const Vmar::Mapping &record, uintptr_t from, uintptr_t limit, size_t pages);

  // Compresses one run of this reservation's own memory, of up to `wanted` and at most kCompressRun
  // pages, and returns how many frames were freed. `cursor` is where to start and receives where
  // the walk stopped, which is limit() once the reservation has nothing more to examine, so
  // repeated calls do not keep compressing the first pages. `looked` is the sweep's budget of
  // entries to examine, and goes down by those this call examined. Called with the region lock
  // held, which the caller releases between runs.
  //
  // A page that did not compress is put back marked (Pte::incompressible), and passed over unless
  // `retry`. With Take::kUnused, one used since the last pass is passed over too, and its record of
  // that cleared; with Take::kNone, every page is. `left` goes up by those passed over so.
  //
  // Only pages this address space owns: anonymous spans, and copied pages in copy-on-write spans.
  // Pageset mappings are compressed by Pageset::compressSome.
  size_t compressRun(size_t wanted, uintptr_t &cursor, size_t &looked, bool retry, Take take,
                     size_t &left);

  // Pages unmapped per run before invalidating and compressing them.
  //
  // On x86-64 the invalidation is an IPI that busy-waits for every processor, so a run of one would
  // pay that per page. On the other side, a run holds the address space's region lock at dispatch
  // level, and every thread of the process that faults, copies a system call's memory or waits on
  // a futex spins until it is released. kernel/memory/compression.md gives measured holds.
  static constexpr size_t kCompressRun = 8;

  // Entries one run examines at most, compressed or not, so a stretch the sweep skips (unwritten
  // copy-on-write pages, lazily freed or compressed ones) does not hold the lock for long either.
  static constexpr size_t kCompressRunLook = 256;

  // Pages mapped ahead: enough to cover a fault's run, so a run costs one trap rather than one per
  // page.
  static constexpr size_t kMapAhead = 16;

  // Maps a pageset at these addresses. Like allocate, it produces no pages; the first touch of each
  // fetches it. Throws BusyException, changing nothing, for an `image` mapping of a pageset
  // something maps writable, or a writable one of a pageset an image mapping shows.
  uintptr_t map(uintptr_t requestedStart, size_t size, MemoryPermissions permissions,
                MemoryPermissions maximumPermissions, MemoryCache cache, PagesetRef pageset,
                size_t pagesetOffset, bool image);

  // The futex queue key for the word at `address`. False if this reservation does not cover the
  // address or the process cannot write it.
  //
  // A pageset mapping is keyed by pageset and offset, so every mapping of one word reaches the same
  // queue. Everything else is this address space's own memory and is keyed by address.
  // Copy-on-write spans count as private, since only copied pages are writable and only writable
  // words get a key.
  bool futexKey(uintptr_t address, FutexKey &key) const;

  // Unmaps one pageset page from this reservation, wherever it appears. Runs with
  // AddressSpace::regionLock_ held.
  //
  // Walks every span rather than looking one up, since a pageset offset does not determine where a
  // reservation mapped it, and the same offset can appear at several addresses (aliases).
  void revoke(const Pageset &pageset, size_t offset, physaddr_t frame);

  // revoke for a run of `count` pages from `offset`, one frame each, zero for a page to leave,
  // invalidating translations once per span rather than once per page.
  void revokeRun(const Pageset &pageset, size_t offset, const physaddr_t *frames, size_t count);

  void revokeAll(const Pageset &pageset);

  // Clears the records of use (Pte::takeAccessed) of a run of `count` pages, at most 64, from
  // `offset`, wherever this reservation shows the frames given, zero for a page to leave. Returns a
  // bit for each page that had one. Not for a guest's memory, whose entries keep none.
  uint64_t takeAccesses(const Pageset &pageset, size_t offset, const physaddr_t *frames,
                        size_t count);

  // Like revoke, but makes each matching entry read-only instead of removing it.
  void writeProtect(const Pageset &pageset, size_t offset, physaddr_t frame);

  // Changes the current permissions over a fully mapped range without exceeding any mapping's
  // ceiling. False if the range has a hole. All checks and allocations happen before any record or
  // entry changes.
  bool protect(uintptr_t start, size_t size, MemoryPermissions permissions);

  // Frees the pages behind a fully mapped range and keeps its records, so each page is produced
  // again at its next touch: zero for anonymous memory, the pageset's page otherwise. False if the
  // range has a hole, having changed nothing.
  bool decommit(uintptr_t start, size_t size);

  // Lazily frees the pages behind a fully mapped range of anonymous memory: they keep their
  // contents until memory runs short, or until a write takes one back (lazyFreeUserPages). False if
  // the range has a hole, and InvalidOperationException if any of it is not anonymous; either way
  // nothing changes. See "Lazily freed memory" in kernel/memory/memory.md.
  bool lazyFree(uintptr_t start, size_t size);

  // Frees up to `wanted` lazily freed pages, from `cursor` on, and returns how many. `cursor`
  // receives where the walk stopped: the reservation's limit if it looked at every page. Runs with
  // the address space's region lock held.
  size_t dropLazy(size_t wanted, uintptr_t &cursor);

  // Releases a range. A pageset no span shows any longer leaves this reservation's reverse map: its
  // entry moves to `unmapped`, which the caller destroys once regionLock_ is released.
  void release(uintptr_t start, size_t size, UnmappedPagesets &unmapped);
  void releaseAll();

  // Records that this reservation maps a pageset, once per pageset regardless of how many spans,
  // and whether a span of it is an image mapping or a writable one. Called from map(), with
  // regionLock_ held. False, recording nothing, if the pageset would then be shown by both.
  bool rememberMapping(const PagesetRef &pageset, bool image, bool writable);

  // The pagesets this reservation maps: the pagesets' reverse map seen from this side. Kept here so
  // the entries are removed with the reservation, so a pageset never walks a missing one.
  std::vector<std::unique_ptr<PagesetMapping>> mapped_;

  // Marks the entry for a pageset a released span showed, for forgetUnmapped to look at.
  void markReleased(const Pageset *pageset);

  // Moves every marked entry whose pageset no span shows any longer to `unmapped`, and updates
  // whether the rest still show it as an image or writable.
  void forgetUnmapped(UnmappedPagesets &unmapped);

  // Unmaps the pages of one span, or the part of it inside a range. Done per span because whether
  // the pages are freed depends on the span's kind, and a range can cross several.
  void unmap(const Mapping &mapping, uintptr_t start, size_t size);

  // Backs the page, unless no span covers it or the span forbids the access. With `blocks`, answers
  // kBlock where the pageset wants a block produced first (Pageset::wantsBlock); the caller asks
  // again without it once it has tried.
  FaultAnswer fault(uintptr_t page, bool write, bool fetch, bool allowPager, bool blocks);

  // Maps the whole block `page` is in with one entry, in a guest's tables, and returns whether it
  // is mapped so. It is not where the block reaches outside `span`, sits differently in the
  // pageset, or is not contiguous in physical memory (Pageset::block). Pages of it mapped one by
  // one before give way to the entry.
  bool mapBlock(const RangeAllocator<Mapping, SpanCharge>::Span &span, uintptr_t page);

  // Whether the kernel may write the present page at `page` through the direct map on a debugger's
  // behalf, giving the reservation its own copy first if it shows a copy-on-write span's shared
  // page, as a write fault would but keeping the span's permissions. Anonymous pages are already
  // the reservation's own, but a lazily freed one is taken back first, as a write would take it;
  // a pageset span's page is only written if the span allows writing, since it is the pageset's.
  // Called with the address space's region lock held.
  bool makePrivate(uintptr_t page);

  // Whether a span covering `page` may currently be executed. Called with the address space's
  // region lock held.
  bool isExecutable(uintptr_t page);

  // The spans, each a node of the table charged to the address space's account.
  using Spans = RangeAllocator<Mapping, SpanCharge>;
  Spans mappings_;

  // What fault reports call this reservation, and the address offsets in it are measured from. See
  // AddressSpace::labelIn. Empty until labelled.
  char label_[kVmarLabelLength] = {};
  uintptr_t labelBase_ = 0;

  AddressSpaceRef space_;
  uintptr_t start_;
  uintptr_t limit_;
};
} // namespace desktop::kernel
