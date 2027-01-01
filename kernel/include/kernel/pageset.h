/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/handle.h>
#include <base/system/pager.h>
#include <base/system/port.h>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive/slist.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <kernel/account.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/observer.h>
#include <kernel/slot_table.h>
#include <kernel/spinlock.h>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace desktop::kernel {

class Pageset;
class PagerRequest;
class PagerState;
class Port;

typedef boost::intrusive_ptr<Pageset> PagesetRef;
typedef boost::intrusive_ptr<PagerRequest> PagerRequestRef;
typedef boost::intrusive_ptr<Port> PortRef;

void intrusive_ptr_add_ref(PagerRequest *request);
void intrusive_ptr_release(PagerRequest *request);

// Pagesets created by one pager, so closing the pager's last handle can reach them.
struct PagerPagesetTag;
using PagerPagesetHook = boost::intrusive::list_base_hook<boost::intrusive::tag<PagerPagesetTag>>;

// Requests outstanding against one pageset, so a pending page can find its request.
struct PagerOutstandingTag;
using PagerOutstandingHook =
    boost::intrusive::list_base_hook<boost::intrusive::tag<PagerOutstandingTag>>;

// Reservations that map one pageset.
struct PagesetMappingTag;
using PagesetMappingHook =
    boost::intrusive::list_base_hook<boost::intrusive::tag<PagesetMappingTag>>;

class Vmar;
typedef boost::intrusive_ptr<Vmar> VmarRef;

class Device;

// Memory allocated for a device, on the list of the device that holds it.
struct DeviceMemoryTag;
using DeviceMemoryHook = boost::intrusive::list_base_hook<boost::intrusive::tag<DeviceMemoryTag>>;

// Pagesets whose pages can be reclaimed: every pageset filled by a pager, plus offered volatile
// ones.
struct ReclaimTag;
using ReclaimHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ReclaimTag>>;

// The views made of one pageset (createView), so revoking it reaches them.
struct PagesetViewTag;
using PagesetViewHook = boost::intrusive::list_base_hook<boost::intrusive::tag<PagesetViewTag>>;

// Pagesets whose pages can be compressed: every pageset the kernel fills with zeroes. This needs
// its own hook because an offered pageset is on both lists, a sweep treats it differently depending
// on which list it came from, and an intrusive hook can only be on one list at a time.
struct CompressTag;
using CompressHook = boost::intrusive::list_base_hook<boost::intrusive::tag<CompressTag>>;

// Reverse-map entry owned by a reservation, holding a reference to its pageset and one of the
// pageset's holds (see Pageset::handleOpened). One entry per reservation avoids attaching hooks to
// spans that split and merge. Kept until the reservation is destroyed or Vmar::release frees the
// last span showing the pageset; a stale entry for a reservation that no longer maps an offset is
// harmless meanwhile.
//
// Destroyed with no lock held: it removes itself from the reverse map and drops its hold, which
// can report the pageset unused, and its reference can be the pageset's last.
struct PagesetMapping : public PagesetMappingHook {
  ~PagesetMapping();

  Vmar *vmar = nullptr;
  PagesetRef pageset;

  // Set while Vmar::release finds out whether any span still shows the pageset.
  bool examine = false;

  // Whether a span in the reservation shows the pageset as part of a program's image, and whether
  // one maps it shared and writable, as the pageset counts them. Changed only under its
  // mappingsLock_, through Pageset::attachMapping and markMapping.
  bool image = false;
  bool writable = false;

  // Links an entry Vmar::release took out of its reservation, for the caller to destroy once the
  // region lock is released.
  boost::intrusive::slist_member_hook<> unmappedHook;
};

// Entries Vmar::release took out of a reservation, waiting to be destroyed. Intrusive so collecting
// them under the region lock allocates nothing.
using UnmappedPagesets = boost::intrusive::slist<
    PagesetMapping,
    boost::intrusive::member_hook<PagesetMapping, boost::intrusive::slist_member_hook<>,
                                  &PagesetMapping::unmappedHook>>;

// Result of looking up one page. kAbsent (kernel memory with no page to show) and kWait (a pager
// page that userspace may still supply) are deliberately distinct.
struct PagesetFault {
  enum class Kind { kReady, kAbsent, kWait, kFailed } kind;
  physaddr_t physical = 0;
  PagerRequestRef request;
  SystemCallError error = SystemCallError::kSuccess;

  // Whether a mapping may map this page writable. False for a pager page not yet written,
  // regardless of the mapping's permissions: the read-only entry sends the first write back through
  // the fault path. It is decided here, under the same lock as the slot, so the mapping installs a
  // consistent result.
  bool writable = false;
};

// A port packet and broadcast wait shared by every thread faulting on the run of pages it covers.
//
// Declared here rather than with the pager because the pageset holds the outstanding requests: a
// pending page finds its request by searching that list, which keeps a slot at eight bytes instead
// of thirty-two.
class PagerRequest : public Object, public QueueHook, public PagerOutstandingHook {
public:
  ObjectType type() const override { return ObjectType::kNone; }

  // `fault` is the offset of the page whose fault makes the request, inside the run.
  static PagerRequestRef create(PortRef port, uintptr_t key, PagerCommand command, size_t offset,
                                size_t length, size_t fault);

  // Queues the packet once unless the page was resolved before the fault path reached this point.
  void announce();

  // Prevents a not-yet-queued packet and wakes every faulter. Safe to call more than once.
  void finish();

  PortPacket packet() const;

  // The requested run, in bytes from the start of the pageset.
  size_t offset() const { return offset_; }
  size_t length() const { return length_; }
  bool covers(size_t at) const { return (at >= offset_) && (at < offset_ + length_); }

  // Whether this asks for a page to be supplied or for permission to write to a present page.
  PagerCommand command() const { return command_; }

  // Why the page at `at` was refused, or kSuccess if it was not: a page the pager failed, or one it
  // would not let be written.
  //
  // Kept on the request rather than the slot because neither is a permanent property of the page: a
  // full volume may have space later, and a server that did not answer may answer the next request.
  // A later fault makes a fresh request. Kept per page because the others of the run may have been
  // answered.
  SystemCallError error(size_t at) const {
    return (refused_.load(std::memory_order_acquire) & bitOf(at))
               ? error_.load(std::memory_order_relaxed)
               : SystemCallError::kSuccess;
  }

  // Records that the page at `at` was refused, before finish() wakes those who ask. A request keeps
  // one error, the last.
  void refuse(size_t at, SystemCallError error) {
    error_.store(error, std::memory_order_relaxed);
    refused_.fetch_or(bitOf(at), std::memory_order_release);
  }

  // The most pages a request may cover, so that refused_ has a bit for each.
  static constexpr size_t kMostPages = 64;

  // Shrinks the request before it is announced.
  //
  // A fault computes the run under the pages lock, but creates the request outside it because
  // creation allocates. By the time it retakes the lock fewer pages may still be free; the request
  // must cover exactly the pages it claimed, since that decides when it is finished.
  void shorten(size_t length);

  // Starts the request at `offset`, inside it, before it is announced, keeping its end: for a
  // window whose pages before the fault were claimed meanwhile.
  void startAt(size_t offset);

private:
  PagerRequest(PortRef port, uintptr_t key, PagerCommand command, size_t offset, size_t length,
               size_t fault);

  // The bit of refused_ for the page at `at`, which the request covers.
  uint64_t bitOf(size_t at) const { return uint64_t{1} << ((at - offset_) / kPageSize); }

  PortRef port_;
  const uintptr_t key_;
  const PagerCommand command_;
  size_t offset_;
  size_t length_;
  const size_t fault_;
  Spinlock queueLock_{"page request queue"};
  bool queued_ = false;
  std::atomic<bool> finished_ = false;

  // The pages refused, a bit each from the request's first, and why.
  std::atomic<uint64_t> refused_ = 0;
  std::atomic<SystemCallError> error_ = SystemCallError::kSuccess;
};

// Physical pages shared by mappings in one or more address spaces. Each mapping
// holds a reference to the pageset. Missing pages are supplied by its source:
// zero-filled memory, a fixed physical range, or a user-mode pager.
//
// Memory the kernel allocates for it is charged to one MemoryAccount; see "Pageset charges" in
// kernel/memory/memory.md.
class Pageset : public Object,
                public PagerPagesetHook,
                public ReclaimHook,
                public CompressHook,
                public DeviceMemoryHook,
                public PagesetViewHook,
                public ChargedPageset {
public:
  // Rights a handle to a pageset can carry. HandleTable::lookup reads the type from here.
  using Rights = PagesetRights;

  ObjectType type() const override { return ObjectType::kPageset; }
  void fillInfo(ObjectInfo &info) override;

  ~Pageset();

  // Pages requested from a pager per fault.
  //
  // Each request costs a message, a wait and a reply, and sequential reads fault on every page, so
  // one page per request would make a megabyte 256 round trips. Sixteen amortizes the round trip
  // without making the pager read 64 KB for a single-page access.
  //
  // The whole run is claimed, so another fault anywhere in it waits on this request instead of
  // making its own, and two requests never both await the same page. They can still cover the same
  // page: one answered for part of its run stays outstanding for the rest, and a page it was
  // answered for may be claimed again (see settle).
  static constexpr size_t kFaultRun = 16;

  // Pages around a fault requested from a pager for a mapping of program code or constant data (an
  // image mapping), which a program reads where its calls lead rather than in order: the window of
  // this many aligned pages holding the fault, as far as its pages around the fault are
  // unrequested. A request costs about the same round trip however much it reads
  // (services/files.md#reading- ahead), and this is the most the file system library fills from one
  // buffer.
  static constexpr size_t kImageFaultWindow = 64;
  static_assert((kFaultRun <= PagerRequest::kMostPages) &&
                (kImageFaultWindow <= PagerRequest::kMostPages));

  // Pages per collect call, limited by the one-bit-per-page result. Callers with more to write call
  // again.
  static constexpr size_t kCollectRun = 64;

  // Zero-filled memory produced on demand. Created by pagesetCreate.
  //
  // Starts empty: pages are claimed by allocate() and produced on first touch, so a pageset of any
  // size costs nothing until used. All produced pages are freed with it.
  static PagesetRef createAnonymous(size_t size);

  // Existing physical memory: the boot archive, the device table, device registers. Every page is
  // present from creation, and nothing is allocated or freed.
  //
  // There is no slot table: the page at an offset is base plus offset, so there is no lock on the
  // fault path.
  //
  // The caller is trusted to name memory that may be handed out; user mode reaches this only after
  // checks.
  static PagesetRef createPhysical(physaddr_t address, size_t size);

  // The same physical memory with one permitted cache mode. Device-aperture views use this so a
  // process cannot create architecturally conflicting aliases of a host mapping.
  static PagesetRef createPhysicalView(physaddr_t address, size_t size, MemoryCache cache);

  // A view of part of a physical pageset with one permitted cache mode, for pagesetCreateView.
  // Throws InvalidParameterException unless `source` is a physical range that is not revoked,
  // allows `cache` and is fewer than kPagesetViewDepth views deep, and OutOfBoundsException for a
  // range past its end.
  //
  // The view holds `source` and is revoked with it (see revokeAll), so a holder of a lent view
  // cannot make one of its own that keeps the range after the lender revokes it. Holding the source
  // is what makes nesting matter: releasing the last view of a chain releases each pageset in it
  // from inside the destructor of the one after, so the depth bounds how deep that goes on a kernel
  // stack.
  static PagesetRef createView(Pageset &source, size_t offset, size_t size, MemoryCache cache);

  // One physically contiguous allocator block, as for a device that needs one run of addresses and
  // has no IOMMU translating them. A translated device's run can be of scattered pages
  // (Device::allocate).
  //
  // `limit` is the end of the physical addresses the pages may occupy, or kNoAddressLimit.
  static PagesetRef createContiguous(size_t size, physaddr_t limit);

  // Fully present and pinned pages, freed one at a time, taken in the largest allocator blocks free
  // up to 2 MB and ordered by physical address, so a device can combine neighbors into
  // scatter/gather runs or map them as large pages. `addresses` receives that same page order.
  //
  // For a device whose IOMMU maps only pages of 2^leastOrder of the processor's, the size is
  // rounded up to a whole number of those, and each is a run of physical memory aligned to its
  // size.
  static PagesetRef createScatter(size_t size, physaddr_t limit, std::vector<physaddr_t> &addresses,
                                  unsigned leastOrder = 0);

  // Memory supplied by a user-mode pager on demand; this is what files are. Created by
  // pagerCreatePageset. Every offset is claimed from the start, and a page costs nothing until it
  // is faulted and the pager supplies it.
  static PagesetRef createPaged(const std::shared_ptr<PagerState> &pager, uintptr_t key,
                                size_t size);

  // Claims a range of pages without producing them; a page is produced when a mapping touches it.
  //
  // Already claimed pages are left alone, so this is idempotent. No-op for a fixed pageset. Costs
  // at most the slot table nodes at the range's two ends, however long it is; throws
  // OutOfMemoryException, claiming nothing, if those cannot be had.
  void allocate(size_t offset, size_t size);

  // Gets or produces the shared page at `offset`. Returns kAbsent for an unclaimed
  // or out-of-range offset, and kWait while a pager request is pending.
  // A write may need a separate pager grant; readers can use the page while it waits.
  // A read that asks the pager asks for kFaultRun pages from `offset`, or with `window` the window
  // of that many aligned pages around it (kImageFaultWindow).
  PagesetFault fault(size_t offset, bool write, bool allowPager = true, size_t window = 0);

  // The page at `offset` for a mapping to show before anything touches it, as Vmar::mapAhead does:
  // fault() for a read without the pager, except that a compressed page, or one being compressed,
  // is left as it is and reported kAbsent. Restoring it would undo the sweep for a page nobody
  // asked for, and every fault in front of it would do so again. So is a page of a block
  // wantsBlock() would have produced whole.
  PagesetFault faultAhead(size_t offset);

  // Has the pageset's pages produced in blocks where it can: a first touch of 2 MB nobody has
  // touched, aligned to its size in the pageset, produces all of it, physically contiguous, for a
  // guest's tables to map with one entry (kernel/guest_blocks.h). Set when a guest first maps the
  // pageset and never cleared. It changes nothing for a pageset whose pages are not produced on
  // touch.
  void preferBlocks() { prefersBlocks_.store(true, std::memory_order_relaxed); }

  // Whether the block holding `offset` is one a fault there should have produced whole first, with
  // produceBlock: nothing in it has been touched, and memory is not short, when the pages of it
  // that are never used would cost too much.
  bool wantsBlock(size_t offset) {
    return prefersBlocks_.load(std::memory_order_relaxed) && blockWanted(offset);
  }

  // Produces the block holding `offset`, zeroed, unless something in it has been produced by then
  // or no block is free, when faults produce its pages one by one. Called without locks, as
  // clearing 2 MB takes too long to hold one.
  void produceBlock(size_t offset);

  // The physical address of the block at `offset`, which is aligned to its size, if every page of
  // it is present and they are contiguous and aligned, so that one entry can map it; zero
  // otherwise. Always zero for a pageset a pager fills, whose pages are written with its leave one
  // at a time.
  physaddr_t block(size_t offset);

  // Copies `length` bytes of kernel memory into the page at `offset`, which they must not run past,
  // as a store through a writable mapping would: a page the pager has not supplied is asked for,
  // and so is permission to write one it has not granted, and each is waited for. For pagesetWrite,
  // which reports what such a store could only fault on.
  //
  // Returns kSuccess, or why the page was not written: the pager's refusal, kOutOfBounds for an
  // offset the pageset does not claim, kCanceled once it is revoked or detached, kBusy while a
  // reservation shows it as part of a program's image, and kInvalid for memory the direct map does
  // not cover.
  SystemCallError write(size_t offset, const void *source, size_t length);

  // Whether pages arrive read-only in a writable mapping so the first write goes to the pager. True
  // only for pager-backed pagesets; zero-filled pages have nowhere to report writes, and fixed
  // memory is not tracked.
  bool tracksWrites() const { return source_ == Source::kPager; }

  // Size in bytes, rounded up to whole pages.
  uint64_t getSize() const { return size_; }

  // Pages its slot table occupies, which follow the pages in use rather than the size. Zero for a
  // fixed pageset, which has no table.
  uint64_t tablePages();

  // Whether the kernel's direct map also covers these pages. If so, mappings must use write-back
  // (the direct map's attribute), since the kernel reads user memory through the direct map and two
  // mappings of one page with different cache types is architecturally undefined on both ports.
  // Also decides whether a copy of a page can be taken.
  bool directMapped() const { return directMapped_; }

  bool allowsCache(MemoryCache cache) const { return !cacheFixed_ || (cache == requiredCache_); }
  bool revoked() const { return revoked_.load(std::memory_order_acquire); }

  // Whether a handle may carry kRevoke, which the creator decides: the rights a creating call gives
  // its handle come from this. Set before the first handle is installed and never changed, so
  // objectInfo's report that a pageset is not revocable holds for its whole life.
  bool revocable() const { return revocable_; }
  void makeRevocable() { revocable_ = true; }

  // Every right, less kRevoke unless revocable(): what the handle a creating call returns carries.
  // A pager's handle also carries kPager, which keeps it from holding the pageset in use.
  PagesetRights creatorRights() const {
    auto rights =
        revocable_ ? PagesetRights::kAll : (PagesetRights::kAll & ~PagesetRights::kRevoke);
    return pager_ ? (rights | PagesetRights::kPager) : rights;
  }

  // Counts the handles and reservations holding a pager-backed pageset, and raises kSignalUnused
  // while there are none. A handle carrying kPager is the pager's and does not count. Moving a
  // handle into or out of a message is neither an open nor a close, so one in transit still holds.
  void handleOpened(HandleRights rights) override;
  void handleClosed(HandleRights rights) override;

  // Permanent, and reaches every view made of this pageset and of those views. Existing page-table
  // entries of all of them are removed before this returns, even when another revoke of any of them
  // is still running; later faults and maps fail. The pageset objects and their handles may survive
  // as revoked capabilities.
  void revokeAll();

  // Physical base address of a fixed or contiguous pageset; zero otherwise.
  physaddr_t address() const { return base_; }

  // Records that a reservation maps this pageset, or no longer does, taking or dropping a hold.
  // Attaching is called with the address space's region lock held, which fixes the ordering between
  // that lock and mappingsLock_. Detaching is called by ~PagesetMapping, with no lock held, since
  // it can report the pageset unused.
  //
  // `image` and `writable` say whether the reservation shows the pageset as part of a program's
  // image and whether it maps it shared and writable. No pageset is shown both ways at once, by one
  // reservation or by two, so a program's code cannot change while it runs: attaching or marking a
  // mapping that would make it so returns false and changes nothing. Marking sets both, and is how
  // a reservation that stopped showing the pageset one way says so. See memory.md#images.
  bool attachMapping(PagesetMapping &mapping, bool image, bool writable);
  bool markMapping(PagesetMapping &mapping, bool image, bool writable);
  void detachMapping(PagesetMapping &mapping);

  // Unmaps one page from every mapping of this pageset without freeing it.
  //
  // Matched by frame as well as offset: between the page leaving its slot and this running, another
  // fault may have installed a different page at the same offset, which must not be unmapped.
  //
  // No pageset lock is held while an address space's lock is taken, which is what makes the reverse
  // map safe.
  void revoke(size_t offset, physaddr_t frame);

  // revoke for a run of `count` pages from `offset`, one frame each, zero for a page to leave, with
  // one invalidation per mapping rather than one per page.
  void revokeRun(size_t offset, const physaddr_t *frames, size_t count);

  // Like revoke, but leaves the page mapped read-only, so the next write marks a collected page
  // dirty again.
  void writeProtect(size_t offset, physaddr_t frame);

  // Frees up to `wanted` pages and returns how many were freed, resuming where the previous call
  // stopped so the same pages are not always chosen.
  //
  // Only pager-backed (and offered volatile) pages can be reclaimed, since the pager can supply
  // them again. Zero-filled pages cannot be recreated, and fixed pages are not the kernel's. Policy
  // lives in reclaim.cpp.
  //
  // With Take::kSeldomUsed, leaves a file's pages found in use on kKeptUses laps (keepsInUse). With
  // Take::kUnused, leaves those in use, and stops where a lap of the pages ends, whatever is still
  // wanted, or takes nothing if another would start less than `rest` after the last did. `now` is
  // the time in microseconds of the monotonic clock. Examines at most `budget` pages and takes
  // those it examined from it.
  size_t reclaimSome(size_t wanted, Take take, uint64_t rest, uint64_t now, size_t &budget);
  size_t reclaimSome(size_t wanted) {
    size_t budget = SIZE_MAX;
    return reclaimSome(wanted, Take::kAny, 0, 0, budget);
  }

  // Pages reclaimSome examines at once: looked up in each mapping, and unmapped from it, with one
  // hold of its address space's region lock and one invalidation each. One bit each in a uint64_t.
  static constexpr size_t kReclaimRun = 64;

  // Whether something maps this, or did less than `within` microseconds before `now`: a file in use
  // is one a program has open, or that one opens again and again.
  bool mappedSince(uint64_t now, uint64_t within);

  // The pages of the file cache this holds: its part of cachedPageCount. Read without the lock, so
  // out of date at once.
  uint64_t cachedPages() const { return cached_.load(std::memory_order_relaxed); }

  // Compresses pages that cannot be dropped, freeing their frames. Returns how many frames were
  // freed, resuming where the previous call stopped. `now` is the time of the sweep, in
  // microseconds of the monotonic clock, which spent() is told walks by; zero leaves spent() false.
  //
  // Only zero-filled pagesets are compressed: pager pages can be dropped instead, and fixed pages
  // are not the kernel's. Offered volatile memory is skipped because dropping it is free, and
  // reclaim.cpp uses it first. A page that did not compress is marked (kIncompressible) and passed
  // over until every kRetryWalks walk. With Take::kUnused, passes over pages in use too, and
  // returns where a walk ends, as AddressSpace::compressSome does.
  size_t compressSome(size_t wanted, uint64_t now = 0, Take take = Take::kAny);

  // As AddressSpace::rested, for this pageset's walks.
  bool rested(uint64_t now, uint64_t rest) const {
    return !walkEnded_ || (now - walkEnded_ >= rest);
  }

  // Where the compression sweep puts this pageset: the highest band rank (bandRank) of the address
  // spaces mapping it and the latest any of them ran, as AddressSpace::lastRan gives it, or `now`
  // for one loaded on a processor, whose root is in `loaded`. A guest's memory has no band, and ran
  // when a processor last entered it. A pageset nothing maps ranks as a process with no band that
  // has never run.
  void sweepOrder(std::span<const physaddr_t> loaded, uint64_t now, unsigned &rank, uint64_t &ran);

  // Whether compressSome would find nothing to take: its last whole walk took nothing and found
  // nothing in use, no page has been made or written by the kernel since, and nothing mapping it
  // has run since that walk began (`ran`, as sweepOrder gives it).
  bool spent(uint64_t ran) const;

  // Walks of a pageset between tries of the pages that did not compress.
  static constexpr uint32_t kRetryWalks = 8;

  // Consecutive pages compressSome takes at once: unmapped from every mapping with one
  // invalidation each, then compressed one by one.
  static constexpr size_t kCompressRun = 8;

  // How long none of a guest's processors must have entered it before compressSome takes memory
  // the guest maps, in microseconds. See kernel/memory/compression.md#guests.
  static constexpr uint64_t kGuestIdle = 10000000;

  // Whether a sweep may compress this pageset. Kept separate from reclaimable(), since the two
  // operations differ and happen at different steps of reclaim.
  bool compressible() const { return (source_ == Source::kZero) && !pinned_; }

  // Whether every page stays at its frame for the pageset's life, as a device reaching it by
  // address needs: true for fixed memory and for a scatter pageset. Such a pageset's pages are
  // never compressed, reclaimed, discarded or taken by supply, and it cannot be resized.
  bool pinned() const { return pinned_ || (source_ == Source::kFixed); }

  // The frame of each page of memory allocated for a device, which createScatter or
  // createContiguous made. False for any other pageset, a view of one included.
  bool deviceFrames(std::vector<physaddr_t> &frames) const;

  // Copies one claimed page into kernel memory, producing a zero page if this is its first use.
  // Returns false for an unclaimed page or one the pager has not supplied.
  //
  // Reads through the direct map, so filling a fault can never fault on its own buffer.
  bool copyPage(size_t offset, void *destination);

  // Removes the page at an offset and returns its frame, leaving the offset claimed and empty.
  // Returns zero if there is no page, which supply reports as the source having nothing there.
  //
  // It does not unmap the page. The caller does that by frame once it owns the page; revoking
  // before taking would let a fault map it straight back.
  physaddr_t takePage(size_t offset);

  // The pager that fills this pageset, or null if the kernel fills it. The pager operations below
  // throw without one.
  const std::shared_ptr<PagerState> &pager() const { return pager_; }

  // Moves a page-aligned range from `from` into this pageset's pages that are awaiting an answer,
  // and wakes their waiters. Supplying more than was requested is allowed, which is how readahead
  // works. Pages already present are skipped, and their source pages left where they are.
  //
  // Frames are moved, not copied. The source keeps its size and claims but loses the pages, so its
  // mappings must be torn down (using the reverse map) and will fault in fresh zero pages. Copying
  // would cost an allocation and a page-sized memcpy for every page of every file read.
  //
  // `from` must be zero-filled: taking a pager-backed page would empty another pager's cache, and
  // fixed pages are not the kernel's to move.
  void supply(size_t offset, Pageset &from, size_t fromOffset, size_t size);

  // Answers the requests for a range's missing pages with `error`, which their waiters wake with.
  // The pages stay missing, so the next access asks again. Pages nothing asked for, and present
  // ones, are left alone.
  void fail(size_t offset, size_t size, SystemCallError error);

  // Gives up the requests for a range's missing pages unanswered: their waiters wake and ask again.
  void releaseRequested(size_t offset, size_t size);

  // Grants write permission for a range once the pager has allocated space for it, and wakes
  // waiting writers.
  void allowWrites(size_t offset, size_t size);

  // Refuses write permission. Waiters wake with `error` and the pages are unchanged, so a later
  // write asks again.
  void refuseWrites(size_t offset, size_t size, SystemCallError error);

  // Withdraws the grants of a range's clean pages, so their next write asks the pager again. Dirty
  // pages keep theirs until collected, and pages with a request outstanding are left to its answer.
  //
  // A clean page is mapped read-only even when granted, since its first write has to mark it dirty,
  // so no mapping needs changing.
  void revokeWrites(size_t offset, size_t size);

  // Copies the dirty pages of a range into `into`, and sets `dirty` to a bitmap of the pages
  // copied. Clean pages are skipped. Throws when a page of `into` cannot be had: `dirty` then names
  // what was copied before it, and the other pages are as dirty as they were.
  //
  // This is the kernel's half of writeback, the reverse of supply; the kernel does not know where
  // the data goes.
  //
  // Each page is marked clean, then write-protected, then copied. A write before the protection is
  // caught by the copy; a write after it faults, asks the pager again and dirties the page again.
  void collect(size_t offset, Pageset &into, size_t intoOffset, size_t size, uint64_t &dirty);

  // Grows the pageset, for a file that grew. Shrinking is refused, since mappings keep their spans
  // and would start faulting on pages that no longer exist. Costs at most a slot table node per
  // level the table gains.
  void resize(size_t size);

  // Discards a range's contents, freeing its pages. The range stays claimed, so the next access
  // asks the pager again, or produces a zero page in a pageset the kernel fills.
  //
  // Used when a file is truncated. The kernel holds the pages and the file's owner tracks its
  // length, so a file truncated and grown again would otherwise read back its old contents.
  //
  // Dirty pages are discarded too: they hold data the file no longer has, and writing them back
  // would write to blocks the file no longer owns. So are compressed pages. Throws for a fixed
  // pageset, whose pages are not the kernel's to free.
  void discard(size_t offset, size_t size);

  // Sets bit i of `bits`, 64 to a word, for each page from `offset` that holds anything: a frame,
  // or a compressed block. At most kPresenceRun pages, page aligned. Throws for a fixed pageset.
  static constexpr size_t kPresenceRun = 4096;
  void presence(size_t offset, size_t size, uint64_t *bits);

  // Stops requests. Supplied pages stay readable, unanswered ones fail, blocked faulters wake, and
  // `complete` says whether a final packet is owed to the pager for this pageset's key.
  //
  // Returns false if already detached or never paged. This is not an error; the destructor calls
  // it.
  bool detach(bool complete);

  // Records that a handle refers to this pageset, so detaching it is worth reporting to the pager.
  void publish() { published_ = true; }

  // Marks the memory volatile (reclaimable) or not, and returns whether all of its contents
  // survived.
  //
  // Only zero-filled pagesets can be volatile; pager pages are already reclaimable, and fixed pages
  // are not the kernel's.
  //
  // Applies to the whole pageset rather than a range, since a partially purged cache is no more
  // useful than an empty one. Callers that lose part of a cache discard the rest: a purge can stop
  // partway, so after one each page reads either as it was or as zeroes.
  //
  // Withdrawing an offer stops a sweep in progress from taking further pages, and returns only once
  // any page the sweep had already taken is unmapped, so no write after it returns is lost.
  bool setVolatile(bool wanted);

  // Whether a sweep may reclaim this: pager-backed memory, or memory a program offered as volatile.
  bool reclaimable() const { return (source_ == Source::kPager) || volatile_; }

  // Whether a program offered this as volatile. Read without the lock by the sweep, which only
  // orders by it.
  bool offered() const { return volatile_; }

  // Whether the memory this holds is charged to an account: memory the kernel allocated for it and
  // that a program controls. Physical pagesets hold no allocated memory, and pager-backed pages are
  // the file cache, which the kernel reclaims on its own.
  bool chargeable() const {
    return (ownership_ != Ownership::kNothing) && (source_ != Source::kPager);
  }

  // Charges an unattributed pageset to `account`: the creator's, as a creating call returns, or the
  // mapper's, as one that lost its account is mapped again. Returns false, changing nothing, if the
  // pageset is already charged, cannot be, or the account is closed.
  bool charge(MemoryAccount &account);

  enum class TransferResult {
    kMoved,

    // Holds no allocated memory, so nobody is charged for it.
    kNotChargeable,

    // `from` is not the account paying for it.
    kNotPayer,

    // `to` is closed: its process has exited.
    kClosed
  };

  // Moves the charge from `from`, which must be paying for it, to `to`, and remembers `from` as
  // the account the charge returns to (see takeLenderLocked). For pagesetCharge.
  TransferResult transfer(const MemoryAccount &from, MemoryAccount &to);

  // Moves the charge to `to`, or to unattributed memory if null, and returns the account that paid
  // until now. ChargeLock (account.cpp) must be held; the caller drops the returned reference after
  // releasing it.
  MemoryAccountRef moveChargeLocked(MemoryAccount *to);

  // The account of the oldest mapping whose address space's account is still open, or null.
  // ChargeLock must be held, since that is what keeps an account open.
  MemoryAccount *oldestMapperLocked();

  // Takes the account that last passed the charge on with transfer, for a payer closing with no
  // mapping to move the charge to: the charge goes back to it if it is still open. Null if the
  // charge was never passed on, or was already taken back. ChargeLock must be held; the caller
  // drops the reference after releasing it.
  MemoryAccountRef takeLenderLocked() { return std::move(lender_); }

private:
  // How an empty slot is filled when its page is requested.
  enum class Source : uint8_t { kZero, kFixed, kPager };

  // What is freed when the last reference goes.
  enum class Ownership : uint8_t { kNothing, kPages, kBlock };

  // Slot encoding. Pages are page-aligned, so every non-page state sets bit zero, and the tag in
  // the low bits says which state.
  //
  // Because only non-page states set bit zero, a present page can use the low bits for the flags
  // below, and a non-page state can stand for a whole span in the slot table (see SlotTable).
  static constexpr physaddr_t kTagMask = 0xf;
  static constexpr physaddr_t kUnallocated = 0x1;
  static constexpr physaddr_t kAllocated = 0x3;
  static constexpr physaddr_t kPending = 0x5;

  // A compressed page, and one being compressed.
  //
  // kCompressed stores its CompressedHandle above the tag, which has more room than the 36 bits a
  // page table entry can spare. kCompressing stores the frame, which still holds the page: the
  // compressor has unmapped it through the reverse map and is reading it. Any access to a page in
  // this state cancels the compression rather than waiting, so nothing here blocks.
  static constexpr physaddr_t kCompressed = 0x9;
  static constexpr physaddr_t kCompressing = 0xb;
  static constexpr unsigned kHandleShift = 4;

  // Flags on a present page of a pager-backed pageset.
  //
  // `kDirty`: written since last collected, so the volume does not yet have its contents.
  // `kBacked`: the pager has granted a kWrite for it, so writes need no further round trip.
  // `kWriting`: a kWrite is outstanding.
  //
  // Collecting a page clears kBacked, copies it, and then clears kDirty. That costs one request per
  // run per flush for pages still being written, but keeps granted-and-uncollected equal to
  // possibly-dirty. See services/files.md.
  static constexpr physaddr_t kDirty = 0x2;
  static constexpr physaddr_t kBacked = 0x4;
  static constexpr physaddr_t kWriting = 0x8;

  // A flag on a present page of a zero-filled pageset: compressSome tried it and it did not
  // compress. Anything that writes the slot again clears it.
  static constexpr physaddr_t kIncompressible = 0x10;

  // How often reclaimSome has lately found a present page of a pager-backed pageset in use, from
  // zero to kMostUses, in two bits. See keepsInUse.
  static constexpr unsigned kUsesShift = 5;
  static constexpr physaddr_t kUsesMask = 0x3 << kUsesShift;
  static constexpr physaddr_t kMostUses = 3;
  static constexpr physaddr_t kKeptUses = 2;
  static bool usedOften(physaddr_t slot) { return ((slot & kUsesMask) >> kUsesShift) >= kKeptUses; }

  static bool present(physaddr_t slot) { return !(slot & 0x1); }

  // Whether reclaim may drop a slot's page. Not a dirty one or one with a write outstanding:
  // dropping a dirty page would lose the write, and the kernel cannot push writeback. The pager
  // pulls it, since pushing would mean allocating a request exactly when memory is short, and its
  // flush makes the page droppable again. See services/files.md.
  static bool droppable(physaddr_t slot) { return present(slot) && !(slot & (kDirty | kWriting)); }

  // Whether a store may go into the page without asking its pager. One dirty and not granted is
  // being collected, and a store to it asks.
  static bool writable(physaddr_t slot) {
    return (slot & (kBacked | kDirty)) == (kBacked | kDirty);
  }

  static physaddr_t frameOf(physaddr_t slot) { return slot & ~(kPageSize - 1); }
  static physaddr_t flagsOf(physaddr_t slot) { return slot & (kPageSize - 1); }
  static physaddr_t tagOf(physaddr_t slot) { return slot & kTagMask; }

  // `initial` is what every slot holds at first: kUnallocated for kernel-filled memory, whose pages
  // are claimed by allocate(), and kAllocated for a pager's, whose every page exists.
  Pageset(Source source, Ownership ownership, size_t size, bool directMapped, physaddr_t base,
          physaddr_t initial, std::shared_ptr<PagerState> pager, uintptr_t key,
          PagerRequestRef completion);

  // Requests that settling slots has answered, taken off the outstanding list with the list's
  // reference, to be finished once the pages lock is released. Intrusive, since settling happens
  // under that lock and the number of requests answered is not known before taking it.
  using FinishedRequests =
      boost::intrusive::list<PagerRequest, boost::intrusive::base_hook<PagerOutstandingHook>>;

  // Finishes each request, refusing it with `error` first unless that is kSuccess, and drops the
  // list's reference. Called with no lock held, since finishing wakes threads.
  static void finish(FinishedRequests &finished);

  // Rounds a requested size up to whole pages. Throws InvalidParameterException for zero or if the
  // rounding overflows, which would otherwise create a tiny pageset for a huge request.
  static size_t roundSize(size_t size);

  // The first and last page of a range, checked to be page-aligned and inside this pageset.
  std::pair<size_t, size_t> pageRange(size_t offset, size_t size) const;

  // All slot writes go through here, so the file cache size and the charge are maintained in one
  // place. Called with pagesLock_ held. The slot must have an entry of its own in the slot table
  // unless the value is unchanged; reserveSlots() gives it one.
  void writeSlot(size_t index, physaddr_t value);

  // Gives each slot of a range an entry of its own, so writeSlot can change it. Throws
  // OutOfMemoryException, changing no slot. Called with pagesLock_ held.
  void reserveSlots(size_t first, size_t count) { slots_.reserve(first, count); }

  // The slot table's report of a node allocated or freed: kernel memory charged with the pages, to
  // payer_. Called with pagesLock_ held, except while the pageset is created or destroyed.
  static void countTable(void *pageset, int64_t pages);

  // A change in the memory this pageset is charged for, applied to its own totals and its
  // account's. Called with pagesLock_ held, except while the pageset is being created and nothing
  // else can reach it.
  void countCharge(int64_t pages, int64_t compressed, int64_t bytes);

  // Returns a slot's page, producing it on first use if this pageset can. Called with pagesLock_
  // held.
  //
  // An unrequested pager slot returns kWait with no request, which is what a nonblocking validation
  // wants and tells fault() to create one.
  PagesetFault produce(size_t index, bool write);

  // wantsBlock() for a pageset that prefers them, and for a slot with pagesLock_ held.
  bool blockWanted(size_t offset);
  bool wantsBlockLocked(size_t index) const;

  // Whether the block of slots from `first` is inside the pageset, claimed, and untouched, in which
  // case one entry of the slot table stands for all of it. Called with pagesLock_ held.
  bool blockBlank(size_t first) const;

  // Restores a compressed or compressing slot to a page, and returns whether the slot now holds
  // one. Other slots are left alone.
  //
  // Both states are undone rather than waited for. A compressing page still has its frame, so the
  // frame is written back and the compressor sees the slot changed. A compressed page is expanded
  // into a new frame. Called with pagesLock_ held; allocating under it is allowed, as produce()
  // does.
  bool restore(size_t index);

  // Collects a reference to every reservation that maps this, under mappingsLock_, so the caller
  // can then take region locks.
  void mappers(std::vector<VmarRef> &into);

  // Whether a guest maps this, and one of its processors has entered it in the last kGuestIdle.
  enum class GuestUse : uint8_t { kNone, kIdle, kRunning };
  GuestUse guestUse();

  // Clears the records that anything used a run of pages, at most 64 from `first`, one frame each,
  // zero for a page to leave. Returns a bit for each page that had one. Skips an address space that
  // has not run since `since`, when an earlier call cleared its records, and a guest, whose entries
  // keep none. Called with no lock held.
  uint64_t takeAccesses(size_t first, const physaddr_t *frames, size_t count, uint64_t since);

  // Whether reclaimSome leaves a file's page that is in use, given whether it was `used` since the
  // last lap, and updates the slot's count of uses.
  //
  // A page used since the last lap stays for one more, which tells a page that is used again from
  // one read once. One found used on kKeptUses laps, or on one if it is of a program's `image`,
  // stays until it has gone unused for longer: its count goes down only on a lap that decays them.
  // So does one read back soon after it was dropped (supply), since it was in use then, on laps too
  // close together to show it. Called with pagesLock_ held.
  bool keepsInUse(size_t index, bool used, bool image);

  // Ends a lap of reclaimSome's at `now` and starts another.
  void endLap(uint64_t now);

  // Collects a reference to every view made of this, under mappingsLock_, so the caller can revoke
  // them without holding it.
  void views(std::vector<PagesetRef> &into);

  // fail() with an error, and releaseRequested() with kSuccess.
  void answerMissing(size_t offset, size_t size, SystemCallError error);

  // The outstanding request awaiting a byte offset, or null: the newest covering it, which is the
  // one that claimed the page last. Called with pagesLock_ held.
  PagerRequest *requestFor(size_t at, PagerCommand command) const;

  // Writes an awaited slot, and moves each request covering it to `finished` if that answers it
  // fully, with `error` recorded on each for the page unless it is kSuccess. Called with pagesLock_
  // held; the caller finishes the requests after releasing it, since finishing wakes threads and
  // must not happen under the fault path's innermost lock.
  //
  // More than one request can cover a page. One answered for the page and still waiting for others
  // stays outstanding, and when the page loses what the answer gave it (a grant revoked or
  // collected, a page reclaimed) the next fault claims it again in a request of its own. Each must
  // finish once none of its own pages waits, so every one covering the page is checked.
  void settle(size_t index, physaddr_t slot, PagerCommand command, FinishedRequests &finished,
              SystemCallError error = SystemCallError::kSuccess);

  // Whether any page a request covers is still waiting on it. Called with pagesLock_ held.
  bool stillPending(const PagerRequest &request) const;

  // Moves a sweep's cursor to the next stored slot, wrapping at the end, and adds the slots it
  // passed to `looked`. Returns false once a whole lap has been looked at. Slots sharing an entry
  // hold no page, so a sweep skips them. `wrapped`, if given, is set if the cursor wrapped. Called
  // with pagesLock_ held.
  bool advance(size_t &cursor, size_t &looked, size_t &index, bool *wrapped = nullptr) const;

  // Ends a walk of compressSome's at `now`.
  void endWalk(uint64_t now);

  // Number of pages from `index` that have not been requested from the pager, up to kFaultRun and
  // the end of the pageset. Called with pagesLock_ held.
  size_t missingRun(size_t index) const;

  // The run of pages around `index` that have not been requested from the pager, within the window
  // of `window` aligned pages holding it and the pageset: its first page, and its length, which is
  // zero if `index` itself has been requested. Called with pagesLock_ held.
  std::pair<size_t, size_t> missingWindow(size_t index, size_t window) const;

  // Number of present pages from `index` without write permission.
  size_t unbackedRun(size_t index) const;

  // Whether a slot is still awaiting an answer to the given kind of request. Called with pagesLock_
  // held.
  static bool awaiting(physaddr_t slot, PagerCommand command);

  // Not const because files can grow. Only increases, under pagesLock_.
  size_t size_;
  const Source source_;
  const Ownership ownership_;
  const bool directMapped_;
  bool cacheFixed_ = false;
  bool revocable_ = false;

  // Set at creation for kernel-filled pages that must stay where they are; see pinned(). Fixed
  // pagesets are pinned by their source and do not set this.
  bool pinned_ = false;

  // See preferBlocks().
  std::atomic<bool> prefersBlocks_ = false;

  // The device holding this pageset's memory, if any, and for a device an IOMMU translates, where
  // the memory starts in its translation. Written under that device's memoryLock_.
  friend class Device;
  Device *device_ = nullptr;
  uint64_t deviceAddress_ = 0;
  MemoryCache requiredCache_ = MemoryCache::kWriteBack;
  std::atomic<bool> revoked_ = false;

  // Physical base of a fixed pageset; unused otherwise.
  const physaddr_t base_;

  // One slot per page, sparse, so what it costs follows the pages in use rather than the size.
  // Unused for a fixed pageset. A slot holding kAllocated is blank: a leaf holding nothing else is
  // freed, which is what returns a pager's table to nothing as reclaim empties it. Under
  // pagesLock_.
  SlotTable slots_;

  // Separate from Object::lock_ for the same reason as AddressSpace::regionLock_:
  // Object::waitMultiple takes that lock on arbitrary objects, so ordering faults against it would
  // order them against every object.
  //
  // This is the innermost lock on the fault path. The fault finds the reservation under
  // AddressSpace::regionLock_ first, and a pageset holds no reference back to an address space, so
  // the order is never reversed.
  Spinlock pagesLock_{"pageset pages"};

  // Paged pagesets only; null or empty otherwise.
  const std::shared_ptr<PagerState> pager_;
  const uintptr_t key_;

  // The packet owed to the pager on detach, allocated up front so shutting down a pager cannot fail
  // for lack of memory.
  PagerRequestRef completion_;

  // Unanswered pager requests, one entry per request, oldest first. Intrusive so a fault can add
  // one under the lock without allocating. The list holds its own reference, managed manually as
  // Port does for queued packets.
  boost::intrusive::list<PagerRequest, boost::intrusive::base_hook<PagerOutstandingHook>>
      outstanding_;

  // Reservations mapping this pageset, and their count so revoke() can size its copy of the list
  // before taking the lock (no allocating under a spinlock).
  //
  // Taken inside AddressSpace::regionLock_, never outside it. Reclaim and supply copy this list and
  // release the lock before taking any region lock.
  boost::intrusive::list<PagesetMapping, boost::intrusive::base_hook<PagesetMappingHook>> mappings_;
  size_t mappingCount_ = 0;
  Spinlock mappingsLock_{"pageset mappings"};

  // The pageset this is a view of, or null. Set by createView before the view is given out, and
  // never changed. A view holds its source, so the source is there for the view's destructor to
  // leave the list below.
  PagesetRef viewOf_;

  // Zero for a pageset that is not a view, and one more than its source's for one that is.
  unsigned viewDepth_ = 0;

  // Views of this pageset, revoked with it. Under mappingsLock_, since the two lists are what
  // revokeAll walks: everything that reaches these pages. Each view holds this pageset, so the list
  // is empty by the time it is destroyed.
  boost::intrusive::list<Pageset, boost::intrusive::base_hook<PagesetViewHook>> views_;

  // How many reservations show this as part of a program's image, and how many map it shared and
  // writable; never both nonzero. Under mappingsLock_.
  size_t imageMappings_ = 0;
  size_t writableMappings_ = 0;

  // Sets what `mapping` counts for, unless the pageset would then be shown as an image and mapped
  // writable at once. Called with mappingsLock_ held.
  bool countMappingLocked(PagesetMapping &mapping, bool image, bool writable);

  // Where the next reclaim sweep of this pageset starts, so repeated sweeps do not always take the
  // same pages.
  size_t reclaimCursor_ = 0;

  // reclaimSome's laps with Take::kUnused: when the one in progress started, and the one
  // before; when the last ended; how many pages the one in progress examined for use, and left as
  // used often; whether the last left too many to be worth another soon; and whether the one in
  // progress lowers counts of uses (keepsInUse), and when one last did. Changed under pagesLock_: a
  // fault short of memory reclaims too.
  uint64_t lapStarted_ = 0;
  uint64_t lapBefore_ = 0;
  uint64_t lapEnded_ = 0;
  size_t lapExamined_ = 0;
  size_t lapOften_ = 0;
  uint64_t decayed_ = 0;
  bool lapPoor_ = false;
  bool lapDecays_ = false;

  // When the last mapping went, in microseconds of the monotonic clock. Under mappingsLock_.
  uint64_t unmapped_ = 0;

  // Where the next compression sweep starts. Separate from the reclaim cursor since the two sweeps
  // look for different pages and a pageset can be on both lists.
  size_t compressCursor_ = 0;

  // The compression sweep's walks of this pageset, as AddressSpace keeps them: when the one in
  // progress started, and the one before, how many pages it took, how many it left that a later one
  // may take, how many walks have ended and when the last did, and when the last that took nothing
  // started. Only the sweep uses them.
  uint64_t walkStarted_ = 0;
  uint64_t walkBefore_ = 0;
  uint64_t walkEnded_ = 0;
  uint64_t walkTaken_ = 0;
  size_t walkLeft_ = 0;
  uint32_t walks_ = 0;
  uint64_t spentSince_ = 0;

  // Pages made present, other than by a compression that failed putting one back, and writes by the
  // kernel, since the pageset was made: what spent() compares with the count at the spent walk.
  std::atomic<uint64_t> changes_{0};
  uint64_t spentChanges_ = 0;

  bool detached_ = false;
  bool published_ = false;

  // Handles without kPager and reservations, for kSignalUnused. Pager-backed pagesets only, and
  // under Object::lock_, which the signal is changed under too, so a rise and a fall cannot leave
  // the signal disagreeing with the count.
  //
  // Signed because handleReplace reports a handle's new rights after installing them, so a close
  // racing it can arrive before the open it follows. The count is right again once both have.
  int64_t holds_ = 0;

  // Adds or drops one hold, changing kSignalUnused when the count leaves or reaches zero.
  void hold();
  void release();

  // Whether the pageset is volatile, and whether any page was dropped while it was. Dropped pages
  // read back as zeroes, indistinguishable from unwritten memory, so `purged_` is the only way a
  // program can tell.
  bool volatile_ = false;
  bool purged_ = false;

  // Pages reclaimSome has emptied from their slots and not yet unmapped. Under pagesLock_; see
  // setVolatile.
  size_t revoking_ = 0;

  // Present pages while this is reclaimable, zero while it is not. Written under pagesLock_.
  std::atomic<uint64_t> cached_{0};

  // The account this is charged to, or null for unattributed memory. Changed under both ChargeLock
  // and pagesLock_, so either lock is enough to read it.
  MemoryAccountRef payer_;

  // The account that passed the charge to payer_ with transfer, as a service passes a client's
  // memory to it, which takes the charge back if payer_ closes with nothing mapping this. Under
  // ChargeLock.
  MemoryAccountRef lender_;

  // What this pageset holds that its account pays for: frames (including one being compressed),
  // compressed pages, and the store bytes those occupy. Kept here so moving the charge moves exact
  // totals. Under pagesLock_.
  uint64_t chargedPages_ = 0;
  uint64_t chargedCompressed_ = 0;
  uint64_t chargedCompressedBytes_ = 0;

  // Pages of slot table nodes, charged to payer_ as kernel memory. Under pagesLock_.
  uint64_t tablePages_ = 0;
};
} // namespace desktop::kernel
