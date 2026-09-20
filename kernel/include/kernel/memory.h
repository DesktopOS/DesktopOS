/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
typedef uint64_t physaddr_t;

// The address space a process's memory lives in. The class itself is internal to the memory
// manager; this declaration is here so that Process can hold one.
class AddressSpace;
typedef boost::intrusive_ptr<AddressSpace> AddressSpaceRef;

void *mapIoSpace(physaddr_t address, size_t size, MemoryPermissions permissions,
                 MemoryCache cache = MemoryCache::kWriteBack);

// Reclaims up to `wanted` pages from eligible pagesets and returns the count.
// Reclaimed offsets remain claimed and can fault pages back in. Call without holding
// locks: reclamation acquires address-space locks. See kernel/memory/memory.md.
size_t reclaimPages(size_t wanted);

// And the rung above it: compresses up to `wanted` pages of anonymous memory in place, answering
// how many frames that gave back. Ahead of the cache in the sweep because what it takes needs no
// pager to bring it back. See kernel/memory/compression.md.
// `fromPagesets` receives how many of them came from pagesets rather than from address spaces,
// which is the one number that says which of the two rungs is doing the work.
size_t compressPages(size_t wanted, size_t &fromPagesets);

// Ends the process holding the most memory of its own, and waits for it to be gone.
//
// The last resort, and it reads as one: it is reached only by a fault that could not be answered
// even after everything reclaimable had been given back, which on a machine with no swap means the
// memory does not exist. False when there was nothing worth ending, or when the process that
// faulted was itself the one chosen -- in which case the caller has nothing to wait for and the
// fault fails the way it always did.
//
// Whoever holds the most of its own is a policy of one line, and a deliberately poor one: it knows
// nothing of what a process is for. It is here because the alternative it replaces is worse -- the
// process that faulted next, which is to say whichever one happened to touch memory first.
bool killLargestProcess();

// Ends the calling process because it has reached the limit set on its address space. True when
// this call is what ended it, which is what tells the fault path to refuse the fault; false for a
// process already on its way out, whose remaining faults are answered normally.
//
// Called from the fault path, which is where memory of one's own comes from. See
// AddressSpace::setPageLimit for what the limit counts and why a fault ends the process rather than
// being refused.
bool endOverLimitProcess();

// Starts the thread that watches how much memory is left. Called once, where the reaper is.
void createReclaimer();

// Says a fault could not be answered until the file cache gave something back, and how often that
// has happened. What makes that path visible: a fault that reclaims and carries on is otherwise
// indistinguishable from one that never wanted for memory.
void countFaultReclaim();
uint64_t faultReclaimCount();

// How much room the machine has left, as a level. Worked out by the sweep and by any fault that had
// to reclaim, against free memory plus the file cache.
MemoryPressure memoryPressure();

// Pretends the machine is short of `pages` more than it is, and says what it was pretending before.
//
// Everything that decides whether the machine is short reads one number -- free pages, plus the
// cache for the level -- and this is subtracted from it. The sweep then compresses and reclaims,
// and the level moves, exactly as they would against a real shortage, while every page is still
// there for whoever asks. Nothing else changes: an allocation is refused only when the pages are
// genuinely gone.
//
// It exists so that the reclaim and pressure paths can be tested without taking the machine's
// memory away from the services running on it, which is a cascade rather than a test. Reachable
// only from a test build; see purgesVolatileUnderPressure and memory.md.
uint64_t setSimulatedShortage(uint64_t pages);

void unmapIoSpace(void *address);

// size_t rather than unsigned, because it is masked against physical addresses. `~(kPageSize - 1)`
// built from a 32-bit type is 0xfffff000, which zero-extends when it meets a 64-bit address and
// takes everything above bit 31 away with it -- so a frame above four gigabytes decoded through
// such a mask comes back as a different, real, page. Every other kPageSize in the tree is already
// a 64-bit type.
constexpr size_t kPageSize = 0x1000;

// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Boot uses these to cover physical
// memory before there is an allocator to build real tables with.
constexpr uint64_t kLargePageSize = 0x40000000;

// The same for a level 2 entry. What a gigabyte cannot express is a boundary inside itself, and
// every boundary that matters -- where RAM stops and device space starts -- falls inside one. So
// boot maps whole gigabytes with the size above and the gigabytes holding a boundary with this
// one, which is as fine as a mapping can be before there is an allocator to build level 1 tables
// with.
constexpr uint64_t kMediumPageSize = 0x200000;

// Global, non-executable direct map at kDirectMapBase + physical address, in level-4 slot 510. A
// gigabyte a region covers entirely is one 1 GiB mapping, a gigabyte no region touches is left
// unmapped, and a gigabyte holding the edge of a region is mapped with 2 MiB entries that stop
// within 2 MiB of where the memory does. Use addresses from the page database, which is what says
// a page is really there.
constexpr uintptr_t kDirectMapBase = 0xffffff0000000000;

// A gigabyte of address space for what boot has to map before the pool exists, which is the
// firmware framebuffer the kernel console draws into. Below the pool at 0xfffffe8000000000 and
// clear of the direct map above; mapped with mapPageRange from machineMapEarlyDevices, which runs
// while the kernel's tables are being built rather than after.
constexpr uintptr_t kEarlyDeviceBase = 0xfffffe0000000000;

inline void *physicalAddressToVirtual(physaddr_t address) {
  return reinterpret_cast<void *>(kDirectMapBase + address);
}

// The first address that is not user space. Everything at or above it is either the non-canonical
// hole or the kernel half, so it is also the bound every pointer arriving from a system call is
// checked against.
constexpr uintptr_t kUserAddressLimit = 0x0000800000000000;

// Whether a range a system call was handed lies entirely in user space. Every handler that takes a
// pointer asks this before doing anything with it.
//
// The subtraction is arranged so that it cannot wrap: address + length would overflow to a small
// number for a large enough length and let the range through.
inline bool isUserRange(const void *address, size_t length) {
  auto start = reinterpret_cast<uintptr_t>(address);
  return (length <= kUserAddressLimit) && (start <= kUserAddressLimit - length);
}

// Kernel virtual pool: reservations round up to a power of two within a 1 GiB arena.
// reserveMapping reserves addresses; commitPages backs a portion with physical memory.
// allocatePool does both. Free by the reservation's starting address; its size is
// recorded by the allocator. Freeing an interior or invalid address panics.
void *allocatePool(size_t size, MemoryPermissions permissions);
void commitPages(void *start, size_t size, MemoryPermissions permissions);
void decommitPages(void *address, size_t size);
void freePool(void *address);
void freeReservation(void *address);
void protectPages(void *start, size_t size, MemoryPermissions permissions);
void *reserveMapping(size_t size);
void initializePool();

// Initial user stack. Leave the highest user page unmapped as a guard and keep
// the stack pointer below kUserAddressLimit (non-canonical on x86-64).
constexpr uintptr_t kUserStackTop = kUserAddressLimit - 0x1000;
constexpr size_t kUserStackSize = size_t{8} * 0x1000;

// Where the arena of a process built through processCreate begins. The kernel's own loader narrows
// the arena of the one process it starts, because it places that image outside the reservation
// system and the arena has to avoid it; a loader in user mode places everything as reservations and
// so gets the whole of the lower half above this.
//
// Not the first page but the first sixty-four kilobytes, so that a null pointer with a structure
// offset or an array index on it still lands on nothing rather than reaching whatever a loader
// happened to put lowest.
constexpr uintptr_t kUserArenaStart = 0x10000;

// What a change to an address space's tables did to the pages it accounts for.
//
// Both are counts and neither is signed: which way they move an address space's totals is the
// caller's to know from what it called. Tables are reported separately from the memory they reach
// because they are never given back until the address space is -- a mapping that goes leaves the
// tables that carried it behind for the next one in the same two megabytes.
struct PageTableChange {
  uint64_t pages;
  uint64_t tables;
};

// What taking a range down gave back.
//
// `owned` is the part of it this address space is the owner of, which is what freeing it actually
// returns to the machine: the rest was a pageset's, shown here and shown elsewhere too. A range can
// be mixed, which is what a copy-on-write span is once some of its pages have been written.
struct PageRelease {
  uint64_t pages;
  uint64_t owned;

  // And how many of the entries named a compressed page rather than a frame. Counted apart from
  // `owned` because a compressed page gave its frame back when it was compressed: what a release
  // returns here is the block, and subtracting it from the resident count a second time would make
  // that count drift.
  uint64_t compressed;

  // And what those blocks occupied, which is what the machine actually gets back for them.
  uint64_t compressedBytes;
};

physaddr_t createUserAddressSpace();
physaddr_t currentPageDirectory();
void destroyUserAddressSpace(physaddr_t root);

// Backs [address, address + size) in `root` with freshly zeroed pages, rounded out to whole pages.
// Pages that are already mapped are left as they are, so segments that share one do not collide.
//
// Answers with what it actually added, which is not what it was asked for whenever a page of the
// range was already there.
PageTableChange allocateUserPages(physaddr_t root, void *address, size_t size,
                                  MemoryPermissions permissions);

// The reverse. Releases every page backing [address, address + size) and shoots the range down.
// Pages in the range that are not mapped are skipped rather than being an error.
//
// Answers with how many entries it took down and how many of those pages were this address space's
// own, which is what the skipping and the mixing make worth reporting. No table goes with them; see
// PageTableChange.
PageRelease freeUserPages(physaddr_t root, void *address, size_t size);

// Takes one page out of an address space, but only if the entry there still names that frame.
//
// By frame rather than by address, because between a pageset giving a page up and this running a
// faulter can have put a different one at the same address -- and unmapping that one would be
// unmapping a page that is legitimately there. The frame is not freed: whoever asked owns it and is
// the one that knows when nothing reaches it any more.
bool unmapUserPageIf(physaddr_t root, void *address, physaddr_t physical);

// Makes one page of an address space read-only, but only if the entry there still names that frame.
//
// By frame for the reason unmapUserPageIf gives. The page stays where it is and the entry stays
// present: what goes is the right to write through it, so that the next write faults and can be
// asked about. A copied page is left alone -- its contents are the address space's own and nothing
// outside is writing them back.
bool protectUserPageIf(physaddr_t root, void *address, physaddr_t physical);

// The same, for pages this address space did not produce and does not own: the entries go and the
// memory stays. A page reached through a pageset belongs to the pageset, which may have it mapped
// elsewhere as well, and gives it back itself when nothing maps it any more.
PageRelease unmapUserPages(physaddr_t root, void *address, size_t size);

// The same again, for a range where the two are mixed. A copy-on-write range holds pages copied
// into it and pages still shown from the pageset behind it, and a software bit in the entry says
// which independently of its current protection.
PageRelease freeCopiedUserPages(physaddr_t root, void *address, size_t size);

// Writes into an address space without loading it, by reaching each destination page through the
// direct map. This is how an image is placed into a process that is not running yet.
//
// False, having copied as far as it got, when a page of the range is not mapped. It reports rather
// than asserting because a page validated a moment ago can be gone again: reclaim takes a pageset's
// page out of every mapping without telling the address space. AddressSpace::copyIn is where that
// is answered, by producing the page again and starting over.
//
// Marked so that ignoring the answer is an error. Every caller outside AddressSpace should be
// reaching this through copyIn rather than directly, and the attribute is what says so at the one
// place a new one would be written.
[[nodiscard]] bool copyToUserAddressSpace(physaddr_t root, void *address, const void *source,
                                          size_t size);

// The other direction, and the one a system call uses to take a pointer argument. Returns false,
// having copied nothing, if any page of the range is unmapped.
//
// Going through the direct map rather than dereferencing the pointer is the point: the kernel is
// running in the caller's address space and could read it directly, but a bad pointer would then
// fault with a kernel code segment and be indistinguishable from a kernel bug -- the fault handler
// would panic rather than blaming the process.
bool copyFromUserAddressSpace(physaddr_t root, void *destination, const void *address, size_t size);

// Loads an address space, if it is not the one already loaded. Every page the kernel cares about is
// global, so this costs the user half's translations and nothing else.
void switchAddressSpace(physaddr_t pageDirectory);
// Puts one page into an address space, building whatever tables are missing above it. The entry
// must not already be present, so this always adds exactly one page; what it answers is the tables
// it had to build, which no caller can work out for itself.
PageTableChange mapUserPage(physaddr_t root, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache);

// Points an entry that is already there at a private copy of its former page, marks the copy as
// belonging to this address space, and shoots down the translation it replaces. The ownership bit
// is separate from write permission so that vmarProtect can make a copied page read-only without
// making it look shared again.
void remapCopiedUserPage(physaddr_t root, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache);

// Changes the permissions of every physical page currently present in a mapped range. Pages a
// demand mapping has not produced yet are skipped; its mapping record supplies the permissions
// when it eventually faults. kNoAccess retains a physical page in a software-only entry, and a
// later call restores it with `cache`.
//
// A shared page in a copy-on-write mapping stays read-only even when `permissions` carries write,
// so that its first write still returns through the fault path to take the copy.
void protectUserPages(physaddr_t root, void *address, size_t size, MemoryPermissions permissions,
                      MemoryCache cache, bool copyOnWrite);

// The physical page backing `address` in `root`, or 0 if nothing is mapped there. Lets a caller
// reach a user page's contents through the direct map without switching address spaces.
physaddr_t userPhysicalAddress(physaddr_t root, void *address);

// Physical buddy allocator. An order requests 2^order contiguous pages aligned to
// that size, up to 4 MiB. Larger orders panic. `limit` is enforced per region;
// regions split at 4 GiB to support that DMA boundary. Zeroing occurs after the
// block leaves the allocator lock.
constexpr unsigned kMaxAllocationOrder = 10;
constexpr physaddr_t kNoAddressLimit = ~physaddr_t{0};

physaddr_t allocatePages(unsigned order, bool zeroed, physaddr_t limit = kNoAddressLimit);
physaddr_t allocatePage(bool zeroed);

// Physical pages the allocator keeps back from ordinary requests, for the code that gives memory
// back. See kernel/memory/memory.md.
//
// Releasing memory is not free of charge: ending a process runs destructors, and a destructor can
// need a list node -- or a slab to cut one from -- before it can hand a gigabyte back. Those
// allocations happen at the emptiest moment there is, because an out-of-memory kill exists only
// where an ordinary allocation has already failed, and one that fails there is an exception thrown
// out of a destructor. That is a panic and not a shortage: the caller is an intrusive_ptr going out
// of scope, and there is nothing in between it and std::terminate.
//
// So the last pages are not handed to whoever asks for them first. A thread inside one of these
// regions may take them and nothing else may, which is what leaves an out-of-memory kill with the
// memory to carry itself out. What belongs in a region is code that gives back more than it takes.
//
// Regions nest, and belong to the thread rather than to the processor: they run at passive level
// and are preempted like anything else. An allocation made by an interrupt or a DPC is charged to
// whichever thread it interrupted, so one landing inside somebody else's teardown is granted a
// reserve it would not have had on its own. That window is a few instructions wide and costs at
// most the pages the interrupt asked for.
class MemoryReserve {
public:
  class Region : private boost::noncopyable {
  public:
    Region();
    ~Region();
  };

  // Whether the running code may draw on the reserve. The physical allocator asks; nothing else
  // needs to.
  static bool available();
};

// What the allocator has left, and what the page database describes. Neither takes the allocator's
// lock; see the note where they are defined.
uint64_t freePageCount();
uint64_t totalPageCount();

// How many pages the file cache is holding, which is what a sweep has to give back from.
//
// An upper bound on what it could actually recover: a page a write has dirtied stays until the
// pager collects it, and this does not tell those apart. Wrong only by what is dirty, and only
// while it is.
uint64_t cachedPageCount();

// How many pages the kernel holds behind its own address space, which is every page commitPages
// ever put there: the slab allocator's growth, kernel stacks, pageset slot tables, the vectors
// behind the range allocators.
uint64_t kernelPageCount();

// Whether an address names memory the page database knows about, which is what says the direct map
// reaches it. The map deliberately does not distinguish RAM from the holes inside it, so this is
// the question to ask before turning a physical address that did not come from the allocator into a
// pointer.
bool isPhysicalMemory(physaddr_t address);

// Gives back the block that begins at `address`, whatever its order -- the size was written where
// the address points when the block was handed out, so the caller does not have to remember it.
//
// An address that is not the first page of an allocated block is a kernel bug with no caller in a
// position to do anything about it, so this panics rather than throwing.
void freePage(physaddr_t address);

// The kernel half of the address space, which every address space shares. These edit the loaded
// tables; the createUserAddressSpace family above edits a set of tables by physical address.
void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache = MemoryCache::kWriteBack);

void unmapPage(void *address, bool freePage);

// Takes one mapping down without invalidating anything, and reports what it was. The translation is
// still live in every processor's cache when this returns, so the caller has to invalidate before
// it gives the page back -- which is the point: a range does that once for all of its pages rather
// than once for each. Zero for a page that was reserved rather than mapped, which is not an error,
// since a reservation may have been committed in part or not at all.
physaddr_t detachPage(void *address);

// The same for a run of pages, with one shootdown for the run instead of one for each. Pages of the
// run that are reserved rather than mapped are skipped, which is what lets a reservation be given
// back without the caller knowing which parts of it were ever committed.
// Answers how many pages it actually took down, which is not how many it was given: a reservation
// may have been committed in part or not at all, and only the mapped ones cost anything.
size_t unmapPageRange(void *address, size_t pages, bool freePages);

// Removes a translation, or every translation if no address is given, from every processor. It is
// an interprocessor interrupt that busy-waits for all of them to answer, so it is not cheap and the
// callers that take down a range trade one of these against a flush of everything.
void invalidateTlb(void *address = nullptr);

// A run of addresses in one shootdown. Past a threshold it flushes everything instead, because the
// cost of carrying the addresses overtakes what keeping the rest of the translations is worth.
void invalidateTlbRange(void *address, size_t pages);

// Gets every processor off `root` and onto `replacement` before the tables behind `root` are freed.
// A processor still translating through pages that have gone back to the free list faults on its
// next instruction, and faults again pushing the frame for that one.
void abandonAddressSpace(physaddr_t root, physaddr_t replacement);
void switchPageTables(physaddr_t address);

template <class T> T pageAlign(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             ~static_cast<uintptr_t>(kPageSize - 1));
}

template <class T> size_t pagesInSpan(T address, size_t size) {
  return ((reinterpret_cast<uintptr_t>(address) & (kPageSize - 1)) + size + kPageSize - 1) /
         kPageSize;
}

template <class T> T pageOffset(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             static_cast<uintptr_t>(kPageSize - 1));
}
} // namespace desktop::kernel
