/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/observer.h>
#include <kernel/spinlock.h>
#include <memory>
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

// The list of pagesets one pager made, which is how closing the last handle to it reaches them.
struct PagerPagesetTag;
using PagerPagesetHook = boost::intrusive::list_base_hook<boost::intrusive::tag<PagerPagesetTag>>;

// The list of requests outstanding against one pageset, which is how a pending page finds the wait
// it belongs to.
struct PagerOutstandingTag;
using PagerOutstandingHook =
    boost::intrusive::list_base_hook<boost::intrusive::tag<PagerOutstandingTag>>;

// The list of reservations that have a window onto one pageset.
struct PagesetMappingTag;
using PagesetMappingHook =
    boost::intrusive::list_base_hook<boost::intrusive::tag<PagesetMappingTag>>;

class Vmar;
typedef boost::intrusive_ptr<Vmar> VmarRef;

// The list of every pageset whose pages can be given back, which is every pageset a pager fills.
struct ReclaimTag;
using ReclaimHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ReclaimTag>>;

// And the list of every pageset whose pages can be compressed instead, which is every pageset the
// kernel fills with zeroes. A hook of its own rather than a second use of the one above, because a
// pageset that has been offered is on both lists at once: what a sweep does to it depends on which
// list it reached it through, and an intrusive hook can only be on one list at a time.
struct CompressTag;
using CompressHook = boost::intrusive::list_base_hook<boost::intrusive::tag<CompressTag>>;

// One entry of a pageset's reverse map: a reservation that maps it, and the pageset it maps.
//
// **Per reservation rather than per page or per span.** A span is a payload of a range allocator
// that splits and merges it as neighbouring addresses change, so a hook inside one would be a hook
// inside something that gets copied; and a hook per page would be the fine reverse map that page
// aging wants and this is not. What this is for is finding the address spaces that could be showing
// a page, which is a question one entry per reservation answers exactly.
//
// Never removed until the reservation goes. A reservation that has stopped mapping the pageset
// costs a walk of its spans that finds nothing, which is cheaper than following every split.
//
// Owned by the reservation and holding a reference to the pageset, so that the order they are
// destroyed in is settled: the entry cannot outlive the list it is on.
struct PagesetMapping : public PagesetMappingHook {
  Vmar *vmar = nullptr;
  PagesetRef pageset;
};

// What asking a pageset for one page found. A missing page of the kernel's own memory and a pager
// page that has to wait are deliberately different: the first means the mapping has nothing to
// show, while the second is an answer userspace can still produce.
struct PagesetFault {
  enum class Kind { kReady, kAbsent, kWait, kFailed } kind;
  physaddr_t physical = 0;
  PagerRequestRef request;
  SystemCallError error = SystemCallError::kSuccess;

  // Whether a mapping may show this page writable. False for a page of a pager's pageset that
  // nothing has written yet, however the mapping was set up: the read-only entry is what brings the
  // first write back through the fault path to be asked about, and it is answered here rather than
  // asked separately so that what a mapping installs is what the slot said under the one lock.
  bool writable = false;
};

// One port packet and one broadcast wait, shared by every thread faulting on the run it covers.
//
// Declared beside the pageset rather than beside the pager because a pageset is what holds the
// outstanding ones: a pending page finds its request by looking through that list, which is what
// lets a slot in the page table below be eight bytes rather than thirty-two.
class PagerRequest : public Object, public QueueHook, public PagerOutstandingHook {
public:
  ObjectType type() const override { return ObjectType::kNone; }

  static PagerRequestRef create(PortRef port, uintptr_t key, PagerCommand command, size_t offset,
                                size_t length);

  // Queues the packet once unless the page was resolved before the fault path reached this point.
  void announce();

  // Prevents a not-yet-queued packet and wakes every faulter. Safe to call more than once.
  void finish();

  PortPacket packet() const;

  // The run of the pageset this asks for, in bytes from its start.
  size_t offset() const { return offset_; }
  size_t length() const { return length_; }
  bool covers(size_t at) const { return (at >= offset_) && (at < offset_ + length_); }

  // What was asked, which is what says whether a slot waiting on this is waiting for a page to
  // arrive or for permission to write to the one that already has.
  PagerCommand command() const { return command_; }

  // Why this was refused, or success for one that was not.
  //
  // On the request rather than on the slot, and it is the one thing a faulter carries across the
  // wait rather than starting over for. A refused write is not a permanent property of the page --
  // a volume that is full now may not be later -- so there is no state to leave behind, and the
  // answer to *this* request is what this request says. A later fault asks again with a fresh one.
  SystemCallError error() const { return error_.load(std::memory_order_acquire); }
  void refuse(SystemCallError error) { error_.store(error, std::memory_order_release); }

  // Narrows what this asks for, before it is announced.
  //
  // A fault works out the run it wants under the pages lock, makes the request outside it -- making
  // one allocates and that lock does not allow it -- and may find fewer pages still free when it
  // comes back. What it claimed is what this request covers, and what it covers is what decides
  // when the request is finished with.
  void shorten(size_t length);

private:
  PagerRequest(PortRef port, uintptr_t key, PagerCommand command, size_t offset, size_t length);

  PortRef port_;
  const uintptr_t key_;
  const PagerCommand command_;
  const size_t offset_;
  size_t length_;
  Spinlock queueLock_;
  bool queued_ = false;
  std::atomic<bool> finished_ = false;
  std::atomic<SystemCallError> error_ = SystemCallError::kSuccess;
};

// A container of physical pages, which vmarMap places in a reservation.
//
// It is not memory that belongs to a process. It exists on its own, and any number of reservations
// in any number of address spaces can have a window onto the same pages. That is what makes it an
// object rather than another kind of Vmar mapping: the pages have to outlive every mapping of them,
// and a reference from each mapping is what says so.
//
// A handle is the only way to reach one, and it may belong to several processes at once.
//
// **One class and three sources.** What separates a pageset of the kernel's own memory, one over
// memory that was already at an address, and one a program outside the kernel fills is the answer
// to a single question -- what a page that is not there yet becomes -- and nothing else. The
// extent, the table of what is claimed, the lock, the sharing and the lifetime are the same in all
// of them. Four classes meant two copies of that table and two state machines over it, and would
// have meant two of everything the page cache goes on to need: the reverse mappings, the reclaim
// states, the dirty bit. See services/files.md.
class Pageset : public Object, public PagerPagesetHook, public ReclaimHook, public CompressHook {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a pageset can only check a pageset's rights.
  using Rights = PagesetRights;

  ObjectType type() const override { return ObjectType::kPageset; }

  ~Pageset();

  // How many pages one fault asks a pager for.
  //
  // A request costs a message, a wait and a reply, and a program reading a file sequentially faults
  // on every page of it -- so one page at a time makes a megabyte two hundred and fifty-six round
  // trips, which is a worse read path than the one demand paging replaces. Sixteen is long enough
  // that the round trip stops dominating and short enough that touching one page of a large file
  // does not make the pager read sixty-four kilobytes nothing will look at.
  //
  // The whole run is claimed, not just asked about: a page of it is one this request will answer
  // for, so a second faulter anywhere in it waits here rather than asking again. Which is also what
  // keeps two requests from ever overlapping, and so from both supplying the same page.
  static constexpr size_t kFaultRun = 16;

  // How many pages one collect answers about, which is what the bit per page in its answer bounds
  // rather than anything about the transfer itself. A caller with more to write asks again.
  static constexpr size_t kCollectRun = 64;

  // The largest pageset with a page table, which is every kind but the fixed one.
  //
  // The bound is really on that table: it is one slot per page and it is built up front, so a
  // gigabyte of pages is two megabytes of slots taken out of a pool that is itself made of
  // committed pages. Refusing a larger request is what keeps one call from spending the kernel's
  // memory describing pages nothing has asked for yet, and the number can rise when the table stops
  // being flat.
  static constexpr size_t kMaxSize = 0x40000000;

  // Memory the kernel produces one zeroed page of at a time. What pagesetCreate makes.
  //
  // A new one is empty. Nothing is allocated until allocate() says which pages, and nothing is
  // produced until a mapping is touched, so a pageset larger than the memory that ends up in it
  // costs only the table. Every page it did produce goes back to the free list with it.
  static PagesetRef createAnonymous(size_t size);

  // Memory that is already at a physical address: the boot archive, the device table, a device's
  // registers. Nothing is produced and nothing is freed, because nothing here made the memory --
  // every page is present from the moment it is created and stays where it is afterwards.
  //
  // So it is a base address and an extent and nothing besides. The page at an offset is arithmetic,
  // which is why one of these has no table to build, no lock to take on the fault path, and no size
  // it refuses that the address space itself would not.
  //
  // It says nothing about what is at that address. The caller is trusted to name memory that may be
  // handed out, which is why nothing reaches this from user mode without being checked first.
  static PagesetRef createPhysical(physaddr_t address, size_t size);

  // One block of the allocator's, which is what pagesetCreateContiguous makes.
  //
  // It exists for devices. A device reads and writes memory by physical address, and there is no
  // IOMMU on either architecture to translate one, so a buffer a device is pointed at has to be
  // contiguous in physical memory and has to have an address the driver can be told. Neither is
  // true of pages gathered one at a time from wherever the allocator had one.
  //
  // `limit` is the highest physical address the pages may occupy, for a device that cannot address
  // all of memory, or kNoAddressLimit for one that can.
  static PagesetRef createContiguous(size_t size, physaddr_t limit);

  // Individually allocated, fully present pages, ordered by physical address so a device can
  // combine neighbours into scatter/gather runs. `addresses` receives that same page order.
  static PagesetRef createScatter(size_t size, physaddr_t limit,
                                  std::vector<physaddr_t> &addresses);

  // Memory a program outside the kernel produces when asked, which is what pagerCreatePageset
  // makes and what a file is. Every offset is claimed from the start and none of them costs a page
  // until something faults on it and the pager answers.
  static PagesetRef createPaged(const std::shared_ptr<PagerState> &pager, uintptr_t key,
                                size_t size);

  // Claims a range of pages, which is what makes them part of the pageset. It does not produce
  // them: a page arrives when a mapping is touched, and until then an allocated page and one that
  // has been touched are the same page of zeroes.
  //
  // Pages that are already claimed are left as they are, so this is idempotent and the caller does
  // not have to know what it did last time. A fixed pageset has every page already and this is
  // nothing to it.
  void allocate(size_t offset, size_t size);

  // The page at an offset, produced if this is the first time anything has asked for it.
  //
  // kAbsent when the offset names no page of this pageset or one that is not claimed, which a
  // mapping reports as a fault it could not resolve: a pageset says which of its pages exist, and a
  // mapping only says where they appear. kWait when a pager has been asked and has not answered.
  //
  // The page is kept, so every mapping of that offset -- in this address space or any other, now or
  // later -- is handed the same page. That is the whole of what sharing means here.
  //
  // `write` says the access that brought this here means to write, which for a pager's page that
  // nothing has written yet is a second question: a page arrives read-only however the mapping was
  // set up, and asking the pager where the bytes will go is what makes it writable. The answer is
  // kWait again, on a request of its own, and the page is already there while it is outstanding --
  // so a reader never waits for a writer.
  PagesetFault fault(size_t offset, bool write, bool allowPager = true);

  // Whether a page of this arrives read-only in a writable mapping, and so whether its first write
  // has to ask. True for a pager's pageset and false for the two the kernel fills itself: there is
  // nowhere for a zeroed page's writes to be sent and a fixed pageset's memory was never the
  // kernel's to track.
  bool tracksWrites() const { return source_ == Source::kPager; }

  // Rounded up to whole pages, which is the size the pageset really has.
  uint64_t getSize() const { return size_; }

  // Whether the kernel's direct map also reaches these pages, which is what decides whether a
  // mapping of them may ask for a cache attribute other than write-back, and whether a copy of one
  // of them can be taken at all.
  //
  // The question is not what the caller wants the memory to behave like. It is whether anything
  // else is already looking at those pages another way: the direct map is write-back, the kernel
  // reads user memory through it rather than through the mapping, and two views of one page with
  // two cache types is architecturally undefined on both ports.
  bool directMapped() const { return directMapped_; }

  // Where a fixed pageset's pages begin, which is the whole reason a contiguous one exists. Zero
  // for a pageset whose pages were gathered rather than placed.
  physaddr_t address() const { return base_; }

  // Says that a reservation has a window onto this, and that one no longer exists. Both are called
  // with the address space's region lock held, which is what makes the ordering between that lock
  // and mappingsLock_ below one way round only.
  void attachMapping(PagesetMapping &mapping);
  void detachMapping(PagesetMapping &mapping);

  // Takes one page out of every mapping of this pageset, wherever they are, without freeing it.
  //
  // By frame rather than by offset alone: between a page leaving a slot and this running, a faulter
  // can have put a different one at the same offset, and taking that one down would be taking down
  // a page that is legitimately there.
  //
  // Holds no lock of this pageset's while it takes an address space's, which is the whole of why
  // the reverse map is safe: the two are never held together in that order.
  void revoke(size_t offset, physaddr_t frame);

  // The same walk, leaving the page where it is and taking away the right to write to it. What
  // makes a collected page dirty itself again the next time anything writes to it.
  void writeProtect(size_t offset, physaddr_t frame);

  // Gives back up to `wanted` of this pageset's pages and answers how many it gave, walking from
  // where the last call left off so that no page is always the one chosen.
  //
  // **Only a pager fills a pageset whose pages can be given back.** One of those can be asked for
  // again, which is the whole of what makes dropping it safe; a zero-sourced page has nowhere to
  // come from a second time and a fixed one was never the kernel's. Nothing here is a policy: what
  // to give back and when is reclaim.cpp's, and this is what it does it with.
  size_t reclaimSome(size_t wanted);

  // The same for pages that cannot be dropped because nothing could fetch them again: they are
  // compressed in place instead, and the frame goes back to the machine. Answers how many frames
  // that gave up, walking from where the last call left off for the same reason reclaimSome does.
  //
  // **Only memory the kernel fills with zeroes.** A pager's pages can already be given back and a
  // fixed pageset's were never the kernel's, so neither has anything to gain by paying for a
  // decompression. Memory that has been offered is refused too, which is not a rule about what can
  // be compressed but about what is worth compressing: dropping an offered page costs nothing at
  // all, and the ladder in reclaim.cpp spends offered memory first.
  size_t compressSome(size_t wanted);

  // Whether a sweep may compress this. The counterpart of reclaimable(), and deliberately not part
  // of it: what the two do to a page is different and so is where they sit in the ladder.
  bool compressible() const { return source_ == Source::kZero; }

  // Copies one claimed page into kernel memory, producing its zero-filled physical page if this is
  // its first use. False for a page nothing claimed, or one a pager has not supplied.
  //
  // Through the direct map rather than through a user pointer, so that filling a fault can never
  // recursively fault on its own buffer.
  bool copyPage(size_t offset, void *destination);

  // Takes the page at an offset out of this pageset and hands it over, leaving the offset claimed
  // and empty. Zero for an offset that has no page, which supply reports as the source having
  // nothing there.
  //
  // What it does not do is take the page out of the mappings of it. The caller does that, by frame,
  // once it owns the page -- which is the order that matters: a page revoked before it was taken
  // could be faulted straight back in.
  physaddr_t takePage(size_t offset);

  // Which pager fills this, or null for a pageset the kernel fills itself. Everything below this
  // line is meaningless without one and says so by throwing.
  const std::shared_ptr<PagerState> &pager() const { return pager_; }

  // Moves a page-aligned range out of `from` into the pages of this that no answer has arrived for,
  // and wakes everything waiting on them. Supplying more than was asked for is allowed, which is
  // what makes readahead expressible.
  //
  // **The frames move rather than being copied.** The source keeps its extent and its claim on
  // those offsets and loses the pages behind them, so a mapping of one faults a fresh page of
  // zeroes afterwards -- which is what any of its mappings has to be taken down to make true, and
  // is why this needs the reverse map. Copying instead would be an allocation and a page of memcpy
  // on every page of every file anything reads.
  void supply(size_t offset, Pageset &from, size_t fromOffset, size_t size);

  // Permanently fails a range that no answer has arrived for, and wakes everything waiting on it.
  void fail(size_t offset, size_t size, SystemCallError error);

  // Says the pager has found somewhere for the bytes of a range to go, so the pages of it may now
  // be written. Wakes every write that was waiting on them.
  void allowWrites(size_t offset, size_t size);

  // And that it has not. The waiters wake with `error` and the pages stay as they were, so a later
  // write asks again rather than meeting a state left behind by this one.
  void refuseWrites(size_t offset, size_t size, SystemCallError error);

  // Takes the dirty pages of a range out of every mapping's reach and copies them into `into`,
  // answering with a bit per page saying which were copied. Clean pages are left alone.
  //
  // The mirror of supply, and the whole of writeback as far as the kernel is concerned: it does not
  // know where the bytes go, only that whoever asked for them is now the one that has them.
  //
  // Each page is cleaned, then write-protected, then copied. That order is what makes it safe: a
  // write landing before the protection is taken is one the copy that follows still catches, and
  // one after it faults, asks the pager again and dirties the page again.
  uint64_t collect(size_t offset, Pageset &into, size_t intoOffset, size_t size);

  // Grows the pageset, which is what a file that grew needs. Shrinking is refused: a mapping keeps
  // the span it was given and would silently start faulting on pages that had gone.
  void resize(size_t size);

  // Throws away what a range holds, so that the pager is asked for it again.
  //
  // What a file that got shorter needs. Its length is the pager's to say and the pages are the
  // kernel's, so a file cut short and grown again would otherwise read back what it held before --
  // the pages are still here, and nothing about a length tells them so.
  //
  // Dirty pages go with the rest. What is being thrown away is bytes the file no longer has, and
  // writing them back would be writing them to blocks that are not its any more.
  void discard(size_t offset, size_t size);

  // Stops requests. Supplied pages stay readable, unanswered ones fail, blocked faulters wake, and
  // `complete` says whether a last packet is owed to the pager for this pageset's key.
  //
  // False for a pageset that was detached already or never had a pager, which is a state rather
  // than a failure -- and has to be, because the destructor is one of the callers.
  bool detach(bool complete);

  // Says that a handle now names this, which is what decides whether detaching it is worth telling
  // the pager about.
  void publish() { published_ = true; }

  // Makes this memory the system may take, or takes that back, and says whether everything it held
  // is still here.
  //
  // Only memory the kernel produces itself can be made volatile. A pager's pages are already the
  // system's to drop and a fixed pageset's were never the kernel's, so neither has anything to
  // offer and both are refused.
  //
  // Whole pageset rather than a range of it, because a half-purged cache is no more useful to a
  // program than an empty one and a program with several caches has several pagesets. `retained`
  // says nothing was dropped while it was volatile, which is the only question worth asking: what
  // a program does with a cache it has lost part of is throw the rest away.
  bool setVolatile(bool wanted);

  // Whether this is memory a sweep may take. A pager fills one kind and a program has offered the
  // other, and reclaim treats them alike.
  bool reclaimable() const { return (source_ == Source::kPager) || volatile_; }

private:
  // What a slot with no page in it becomes when something asks for that page.
  enum class Source : uint8_t { kZero, kFixed, kPager };

  // What becomes of the pages when the last reference to the pageset goes.
  enum class Ownership : uint8_t { kNothing, kPages, kBlock };

  // A slot is one of five things and its low bits say which.
  //
  // Every page the allocator hands out is page aligned, so no address a slot can hold has a low bit
  // set, and every state that is not a page is built out of that rather than out of addresses the
  // allocator happens never to produce. A failed page carries the error it failed with in the bits
  // above the tag, which is what keeps a permanent failure to eight bytes as well.
  //
  // Every state that is not a page has bit zero set, which is what leaves the bits above it free on
  // a slot that is one: a present page carries its frame and the three flags below in the same
  // eight bytes.
  static constexpr physaddr_t kTagMask = 0xf;
  static constexpr physaddr_t kUnallocated = 0x1;
  static constexpr physaddr_t kAllocated = 0x3;
  static constexpr physaddr_t kPending = 0x5;
  static constexpr physaddr_t kFailed = 0x7;

  // A page held compressed, and one being compressed right now.
  //
  // kCompressed carries its CompressedHandle in the bits above the tag, which a slot has far more
  // room for than the thirty-six a page table entry can spare. kCompressing carries the frame,
  // which is still allocated and still holds the page: the compressor has taken the right to write
  // to it away through the reverse map and is reading it. Anything that writes to a page in that
  // state cancels the compression rather than waiting for it, so there is no third party to wake
  // and nothing here that blocks.
  static constexpr physaddr_t kCompressed = 0x9;
  static constexpr physaddr_t kCompressing = 0xb;
  static constexpr unsigned kHandleShift = 4;
  static constexpr unsigned kErrorShift = 4;
  static constexpr physaddr_t kErrorLimit = 0x100;
  static_assert(kPageSize > (kFailed | ((kErrorLimit - 1) << kErrorShift)));

  // What a present page of a pager-filled pageset has had done to it.
  //
  // `kDirty` is a page written since the last time it was collected, and so a page the volume does
  // not yet hold the bytes of. `kBacked` is one the pager has answered a kWrite for, which is what
  // says a write to it needs no second round trip. `kWriting` is one a kWrite is outstanding on.
  //
  // Backing is dropped along with the dirt when a page is collected, deliberately: it costs one
  // request per run per flush for a page still being written, and in exchange what the pager has
  // granted and not yet collected is exactly what may be dirty. See services/files.md.
  static constexpr physaddr_t kDirty = 0x2;
  static constexpr physaddr_t kBacked = 0x4;
  static constexpr physaddr_t kWriting = 0x8;

  static bool present(physaddr_t slot) { return !(slot & 0x1); }
  static physaddr_t frameOf(physaddr_t slot) { return slot & ~(kPageSize - 1); }
  static physaddr_t flagsOf(physaddr_t slot) { return slot & (kPageSize - 1); }
  static physaddr_t tagOf(physaddr_t slot) { return slot & kTagMask; }
  static physaddr_t failedSlot(SystemCallError error);
  static SystemCallError errorOf(physaddr_t slot);

  Pageset(Source source, Ownership ownership, size_t size, bool directMapped, physaddr_t base,
          std::vector<physaddr_t> slots, std::shared_ptr<PagerState> pager, uintptr_t key,
          PagerRequestRef completion);

  // Rounds a size a caller asked for up to whole pages, throwing InvalidParameterException when it
  // is zero or when the rounding wraps. The second is the one worth having: a rounding that wrapped
  // would build a tiny pageset for an enormous request rather than refusing it.
  static size_t roundSize(size_t size);

  // The first and last page of a range, checked to lie inside this pageset and to be page aligned.
  std::pair<size_t, size_t> pageRange(size_t offset, size_t size) const;

  // The one place a slot is written, so that the size of the file cache is maintained in a single
  // place rather than at each of the several sites a page arrives or leaves. Called with pagesLock_
  // held, like everything else that touches the table.
  void writeSlot(size_t index, physaddr_t value);

  // What a slot says, producing its page if this is the first time anything has asked for one and
  // the pageset is the kind that can. Called with pagesLock_ held.
  //
  // A pager's slot that nothing has asked about yet answers kWait with no request, which is both
  // what a nonblocking validation wants to hear and what tells fault() to go and make one.
  PagesetFault produce(size_t index, bool write);

  // Puts a page back where a slot says it went, for a slot that is compressed or being compressed.
  // Leaves anything else alone and answers whether the slot is now a page.
  //
  // Both states are undone rather than waited for. A page being compressed still has its frame, so
  // undoing it is writing the frame back and letting the compressor find the slot changed; a page
  // that has been compressed is expanded into a fresh frame. Called with pagesLock_ held, and it
  // allocates -- which this lock allows, produce() having always done it for a page of zeroes.
  bool restore(size_t index);

  // Every reservation that has a window onto this, with a reference to each, taken and let go of
  // under mappingsLock_ so that the walk that follows can take a region lock.
  void mappers(std::vector<VmarRef> &into);

  // The request covering a byte offset, or null. Called with pagesLock_ held.
  PagerRequest *requestFor(size_t at, PagerCommand command) const;

  // Takes a finished request off the outstanding list and drops the reference the list held.
  // Called with pagesLock_ held.
  void retire(PagerRequest &request);

  // Writes a slot that was waiting for an answer and hands back the request that has now been
  // answered in full, or null if it still covers a page nobody has answered for. Called with
  // pagesLock_ held; whoever gets the request finishes it outside the lock, because finishing wakes
  // threads and a wake must not run with the innermost lock of the fault path held.
  PagerRequestRef settle(size_t index, physaddr_t slot, PagerCommand command);

  // Whether any page a request covers is still waiting on it. Called with pagesLock_ held.
  bool stillPending(const PagerRequest &request) const;

  // How many pages from here on nothing has asked the pager about yet, bounded by kFaultRun and by
  // the end of the pageset. Called with pagesLock_ held.
  size_t missingRun(size_t index) const;

  // The same for pages that are there and that nothing has asked permission to write to.
  size_t unbackedRun(size_t index) const;

  // Whether a slot is one the given kind of request is still owed an answer for. Called with
  // pagesLock_ held.
  static bool awaiting(physaddr_t slot, PagerCommand command);

  // Not const, because a file that grows grows this. Only ever upwards, and only under pagesLock_.
  size_t size_;
  const Source source_;
  const Ownership ownership_;
  const bool directMapped_;

  // Where the pages are, for a fixed pageset. Nothing to the others.
  const physaddr_t base_;

  // One slot per page, and empty for a fixed pageset whose pages are arithmetic. Resized only by
  // resize(), which builds the replacement outside the lock and swaps it in under one.
  //
  // Flat and eager because the page fault handler writes into it and may not allocate: a slot it
  // can index is a slot it can fill without asking anyone for memory. A structure that grew as
  // pages arrived would allocate on exactly that path, and the range allocator the reservations use
  // would allocate on every page besides -- it earns its keep by merging neighbouring spans that
  // carry equal payloads, and a per-page physical address is a payload no two spans can ever share.
  //
  // The price is eight bytes per page of the pageset, spent at creation whether or not the pages
  // ever are. When that stops being affordable the answer is a second level whose leaves allocate()
  // allocates, which keeps the fault path allocation free for the same reason.
  std::vector<physaddr_t> slots_;

  // Its own lock rather than Object::lock_, for the reason AddressSpace::regionLock_ is its own:
  // that one is taken by Object::waitMultiple on arbitrary objects, and ordering a page fault
  // against it would order this against every object in the system.
  //
  // It is the innermost lock a fault takes. The fault finds the reservation covering the address
  // under AddressSpace::regionLock_ and only then asks the pageset, and a pageset holds no
  // reference back to any address space, so there is no other direction for the pair to be taken
  // in.
  Spinlock pagesLock_;

  // Everything below is a paged pageset's, and null or empty for the rest.
  const std::shared_ptr<PagerState> pager_;
  const uintptr_t key_;

  // The one packet detaching owes the pager, made when the pageset is so that shutting a pager down
  // cannot fail for want of memory.
  PagerRequestRef completion_;

  // What has been asked of the pager and not yet answered, one entry per request rather than one
  // per page. Intrusive, so that a fault attaches one without allocating under the lock: the record
  // is the request, and it was made before the lock was taken. The list holds a reference of its
  // own, added and dropped by hand the way Port does for the packets it queues.
  boost::intrusive::list<PagerRequest, boost::intrusive::base_hook<PagerOutstandingHook>>
      outstanding_;

  // Which reservations have a window onto this, and how many -- the count so that the walk in
  // revoke() can size its copy of the list before it takes the lock, there being no allocating
  // under one.
  //
  // Its own lock, taken inside AddressSpace::regionLock_ and never the other way round. Reclaim
  // and supply both need to reach an address space from a pageset, and what makes that safe is
  // that they copy this list and let go of it before they take a region lock.
  boost::intrusive::list<PagesetMapping, boost::intrusive::base_hook<PagesetMappingHook>> mappings_;
  size_t mappingCount_ = 0;
  Spinlock mappingsLock_;

  // Where the next sweep of this pageset begins. A cursor rather than the start, so that a pageset
  // swept twice does not give back the same pages twice and keep the rest for ever.
  size_t reclaimCursor_ = 0;

  // And where the next compressing sweep does, which is a second cursor rather than a shared one:
  // the two walks are looking for different things and a pageset can be on both ladders at once.
  size_t compressCursor_ = 0;

  bool detached_ = false;
  bool published_ = false;

  // Whether the system may take these pages, and whether it has since it was allowed to. The second
  // is the whole of what a program gets back when it takes the offer away: a page that was dropped
  // reads as zeroes afterwards, which is indistinguishable from one that was never written, so
  // there is nothing in the memory itself for a program to test.
  bool volatile_ = false;
  bool purged_ = false;
};
} // namespace desktop::kernel
