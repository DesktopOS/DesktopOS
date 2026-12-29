/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/layout.h>

namespace desktop::kernel {
typedef uint64_t physaddr_t;

// A process's address space. The class is internal to the memory manager; it is declared here so
// Process can hold one.
class AddressSpace;
typedef boost::intrusive_ptr<AddressSpace> AddressSpaceRef;

void *mapIoSpace(physaddr_t address, size_t size, MemoryPermissions permissions,
                 MemoryCache cache = MemoryCache::kWriteBack);

// Which pages may be taken to make room; see kernel/memory/memory.md#pages-in-use.
enum class Take : uint8_t {
  // None: passes them as kUnused does, only to tell later which are in use.
  kNone,

  // Those not used since they were last passed. Passing one that was clears the record of it, so
  // that the next pass can tell. Only where recordsAccesses().
  kUnused,

  // Pages of the file cache other than those found in use again and again: ones used once, however
  // lately.
  kSeldomUsed,

  // Any, in use or not.
  kAny,
};

// Reclaims up to `wanted` pages from eligible pagesets and returns the count, examining at most
// `budget` pages and taking those it examined from it. With Take::kUnused, passes each pageset no
// more often than every `rest` microseconds. Reclaimed offsets remain claimed and can
// fault pages back in. Call without holding locks: reclamation acquires address-space locks. See
// kernel/memory/memory.md#the-file-cache.
size_t reclaimPages(size_t wanted, Take take, uint64_t rest, size_t &budget);

// Frees up to `wanted` lazily freed pages, across every process, and returns how many. Tried before
// anything else, since nothing needs what they hold. Call without holding locks: it takes address
// space locks. See "Lazily freed memory" in kernel/memory/memory.md.
size_t dropLazyPages(size_t wanted);

// Ends the process that owns the most memory and waits for it to exit.
//
// The last resort: called only when a fault cannot be satisfied even after reclaiming everything
// possible, which without swap means the memory does not exist. Returns false if there was nothing
// worth ending, or if the faulting process was the one chosen, in which case the fault fails as
// before.
//
// "Largest process" is a deliberately simple policy that knows nothing about what a process is for.
// It is still better than the alternative, which is failing whichever process faulted next.
bool killLargestProcess();

// Ends the calling process because it has reached its address space's page limit. Returns true if
// this call ended it, telling the fault path to refuse the fault; false if the process was already
// exiting, in which case its remaining faults are handled normally.
//
// Called from the fault path. See AddressSpace::setPageLimit for what the limit counts and why the
// process is ended rather than the fault refused.
bool endOverLimitProcess();

// Starts the thread that monitors free memory. Called once, alongside the reaper.
void createReclaimer();

// For a thread whose allocation has just failed: frees lazily freed pages, then pages of the file
// cache, enough for its allocation and the ones right behind it. Returns whether it freed any, when
// trying again is worth it. Call without holding locks, as reclaimPages.
bool reclaimForAllocation();

// Whether free memory has fallen so near the reserve that a system call might not find what it
// allocates. Set by the physical allocator and cleared by makeRoom.
extern std::atomic_bool RoomShort;

// Reclaims as reclaimForAllocation does, before a system call runs rather than once it has failed:
// most calls cannot try again part way, and few of their callers can do without what they asked
// for. The dispatcher calls it, holding no locks.
void reclaimForCall();
inline void makeRoom() {
  if (RoomShort.load(std::memory_order_relaxed)) {
    reclaimForCall();
  }
}

// How many times either freed something. Without this, a fault that reclaims and continues is
// indistinguishable from one that never lacked memory.
uint64_t faultReclaimCount();

// File pages dropped to make room since boot, and how often a program then waited for one within
// 10 s: it was dropped while in use. The counterpart of quickDecompressionCount.
uint64_t dropCount();
uint64_t quickRefetchCount();

// Current memory pressure level, computed by the sweep and by any fault that had to reclaim, from
// free memory plus the clean part of the file cache.
MemoryPressure memoryPressure();

// Makes the machine behave as if it had `pages` fewer free pages, and returns the previous value.
//
// Everything that measures memory pressure reads free pages (plus the clean cache, for the pressure
// level), and this is subtracted from that. The sweep then compresses and reclaims and the level
// changes as with a real shortage, but every page is still available and allocations only fail when
// memory is really gone.
//
// This allows testing reclaim and pressure without starving the running services. Only reachable
// from a test build; see purgesVolatileUnderPressure and memory.md.
uint64_t setSimulatedShortage(uint64_t pages);

void unmapIoSpace(void *address);

// size_t rather than unsigned, because it is used in masks against physical addresses. A 32-bit
// `~(kPageSize - 1)` is 0xfffff000, which zero-extends against a 64-bit address and clears
// everything above bit 31, turning a frame above 4 GB into a different, real page.
constexpr size_t kPageSize = 0x1000;

// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Boot uses these to cover physical
// memory before there is an allocator to build real tables with.
constexpr uint64_t kLargePageSize = 0x40000000;

// Same for a level 2 entry. Boundaries between RAM and device space usually fall inside a gigabyte,
// so boot maps whole gigabytes with kLargePageSize and the gigabytes containing a boundary with
// this, which is as fine as it can go before there is an allocator to build level 1 tables. A
// guest's memory is mapped in pages of this size too (kernel/guest_blocks.h).
constexpr uint64_t kMediumPageSize = 0x200000;

// Where boot reaches the first gigabyte of physical memory before the kernel's own address space
// exists: low RAM, the image with it, on the PC (kernel_mapping_addr in its link.ld), and devices
// on aarch64, which links its image in the gigabyte after.
constexpr uintptr_t kLinkMappingBase = 0xffffffff80000000;

// The regions' places with aslr=0, which Layout starts with; see kernel/layout.md. The direct map
// is level-4 slot 510, the pool's 1 GB arena starts slot 509, and the self map, on x86-64 only, is
// slot 256. The early devices' fixed place is the architecture's, kFixedEarlyDeviceBase in
// <arch/pte.h>.
constexpr uintptr_t kFixedDirectMapBase = 0xffffff0000000000;
constexpr uintptr_t kFixedPoolBase = 0xfffffe8000000000;
constexpr unsigned kFixedSelfMapSlot = 256;

// Global, non-executable direct map at Layout.directMap, of the 512 GB of physical address space
// from the gigabyte holding the machine's lowest memory. A gigabyte fully covered by a memory
// region uses one 1 GB mapping, a gigabyte with no memory is left unmapped, and a gigabyte
// containing a region boundary uses 2 MB entries ending within 2 MB of the boundary. Only use
// addresses the page database knows about.
inline void *physicalAddressToVirtual(physaddr_t address) {
  return reinterpret_cast<void *>(Layout.directMapOffset + address);
}

// The first address that is not user space; everything above is the non-canonical hole or the
// kernel. Every pointer from a system call is checked against it.
constexpr uintptr_t kUserAddressLimit = 0x0000800000000000;

// Where a process's memory ends: a page short of kUserAddressLimit, which no process can map. On
// x86_64 a system call instruction at the end of that page would return to the first non-canonical
// address, and sysretq and iretq both fault on one in ring zero. aarch64 has the same limit.
constexpr uintptr_t kUserMappingLimit = kUserAddressLimit - kPageSize;

// Whether a range passed to a system call lies entirely in user space. Every handler that takes a
// pointer checks this first.
//
// Written as a subtraction so it cannot wrap; address + length could overflow and pass.
inline bool isUserRange(const void *address, size_t length) {
  auto start = reinterpret_cast<uintptr_t>(address);
  return (length <= kUserAddressLimit) && (start <= kUserAddressLimit - length);
}

// What the kernel holds physical pages for, as systemMemoryInfo reports them.
enum class KernelUse : uint8_t {
  // The slab allocator: every kernel object, and every buffer allocated with new or malloc.
  kHeap,

  // Thread kernel stacks, and the stacks each processor starts and handles faults on.
  kStacks,

  // Page tables mapping the kernel's half of the address space, which are never freed, and the
  // nodes of pagesets' slot tables. Tables for user addresses are counted per address space
  // instead.
  kTables,

  // Tables read by hardware or user space rather than the kernel's own code: the device table and
  // the interrupt translation tables. Taken from the page allocator directly, not the pool.
  kDevices,

  kCount,
};

// Kernel virtual pool: reservations round up to a power of two within a 1 GB arena.
// reserveMapping reserves addresses; commitPages backs a portion with physical memory.
// allocatePool does both. Free by the reservation's starting address; its size is
// recorded by the allocator. Freeing an interior or invalid address panics.
//
// The pages committed are counted against `use`, which the matching decommitPages or freePool must
// name too.
//
// Each throws OutOfMemoryException when it cannot have its pages, but for tryAllocatePool, which
// returns null and throws nothing on the way: the kernel heap uses it, and throwing allocates the
// exception from the heap.
void *allocatePool(size_t size, MemoryPermissions permissions, KernelUse use);
void *tryAllocatePool(size_t size, MemoryPermissions permissions, KernelUse use);
void commitPages(void *start, size_t size, MemoryPermissions permissions, KernelUse use);
void decommitPages(void *address, size_t size, KernelUse use);
void freePool(void *address, KernelUse use);
void freeReservation(void *address);
void protectPages(void *start, size_t size, MemoryPermissions permissions);
void *reserveMapping(size_t size);
void initializePool();

// Initial user stack, at the top of what a process can map. The page above, which none can, is its
// guard.
constexpr uintptr_t kUserStackTop = kUserMappingLimit;
constexpr size_t kUserStackSize = size_t{8} * 0x1000;

// The effect of a page table change on an address space's page counts.
//
// Both are unsigned; the caller knows which direction they apply. Tables are reported separately
// because they outlive the pages they map: unmapping a range leaves its tables for the next mapping
// nearby, and freeUserTables frees only those a release covers entirely.
struct PageTableChange {
  uint64_t pages;
  uint64_t tables;
};

// What unmapping a range released.
//
// `owned` is the part this address space owned, which is what freeing actually returns to the
// machine; the rest belonged to a pageset. A copy-on-write span can contain both once some pages
// are written. Neither counts lazily freed pages, which have a count of their own.
struct PageRelease {
  uint64_t pages;
  uint64_t owned;

  // Lazily freed pages whose frames went back to the machine. They are owned but counted in
  // neither field above, as the address space counts them in neither its resident nor its private
  // pages. See "Lazily freed memory" in kernel/memory/memory.md.
  uint64_t lazy;

  // Entries that referred to a compressed page rather than a frame. Counted separately because the
  // frame was already freed at compression; subtracting it from the resident count again would make
  // the count drift.
  uint64_t compressed;

  // Bytes occupied by those compressed blocks, which is what the machine actually gets back.
  uint64_t compressedBytes;

  // Page table pages freed, which only freeUserTables does.
  uint64_t tables;
};

// An address space's root and its tag; see <kernel/user_tables.h>. The functions below that
// invalidate translations or fill in entries take this, and those that only read or clear entries
// take the root.
struct UserTables;

physaddr_t createUserAddressSpace();

// The empty top-level table of a guest's physical memory, which the calls below then take as they
// do a process's, in a UserTables that says it is a guest's. On x86_64 the processor reads it as
// AMD's nested tables, which have the format of its own. On aarch64 EL2 reads the table its first
// entry points at, which these make and which stays, as the second stage of the guest's
// translation (<arch/hyp.h>).
physaddr_t createGuestTables();

// The pages createGuestTables makes.
#if defined(__aarch64__)
constexpr size_t kGuestTablePages = 2;
#else
constexpr size_t kGuestTablePages = 1;
#endif
physaddr_t currentPageDirectory();
void destroyUserAddressSpace(physaddr_t root);

// Backs [address, address + size) in `root` with zeroed pages, rounded out to whole pages. Pages
// already mapped are left alone, so segments sharing a page do not collide.
//
// Returns what was actually added, which is less than requested when some pages were already
// mapped.
PageTableChange allocateUserPages(const UserTables &tables, void *address, size_t size,
                                  MemoryPermissions permissions);

// Frees every page backing [address, address + size) and invalidates the range. Unmapped pages are
// skipped, and so are missing tables, at every level, so the cost follows what is mapped rather
// than the size of the range.
//
// Returns the number of entries removed and how many of those pages this address space owned.
// Tables are not freed; see freeUserTables.
PageRelease freeUserPages(UserTables &tables, void *address, size_t size);

// Frees the page tables that lie entirely inside [address, address + size) and map nothing, once
// no processor can still hold a translation through them. Called after a release or decommit has
// unmapped everything in the range. Tables reaching outside it are left, so a release never frees
// one another range is using, and the root is never freed. Returns the count in `tables`.
PageRelease freeUserTables(UserTables &tables, void *address, size_t size);

// Unmaps one page, but only if the entry still refers to `physical`.
//
// Matched by frame because, between a pageset giving up the page and this call, a fault may have
// mapped a different page at the same address, which must stay. The frame is not freed; the caller
// owns it.
bool unmapUserPageIf(UserTables &tables, void *address, physaddr_t physical);

// unmapUserPageIf for a run of pages from `address`, one frame each, zero for a page to leave,
// invalidating the run's translations once rather than a page at a time: on x86-64 that is one
// round of interrupts to the processors running the address space rather than one per page. Returns
// how many entries it removed.
size_t unmapUserPagesIf(UserTables &tables, void *address, const physaddr_t *frames, size_t count);

// Makes one page read-only, but only if the entry still refers to `physical` (see unmapUserPageIf).
// The page stays mapped; only write access is removed, so the next write faults. Copied pages are
// skipped, since they belong to this address space and are not written back.
bool protectUserPageIf(UserTables &tables, void *address, physaddr_t physical);

// Like freeUserPages, for pages owned by a pageset: the entries are removed but the memory is not
// freed. The pageset may map the page elsewhere and frees it itself.
PageRelease unmapUserPages(UserTables &tables, void *address, size_t size);

// Like freeUserPages, for a copy-on-write range containing both copied pages and pages still shared
// from the pageset. A software bit in each entry records which, independently of its protection.
PageRelease freeCopiedUserPages(UserTables &tables, void *address, size_t size);

// Lazily frees the anonymous pages backing [address, address + size): each resident page, kNoAccess
// ones included, keeps its frame and contents behind an entry the processor cannot use
// (Pte::Type::kProtected) marked lazily freed (Pte::lazy), and the range's translations are
// invalidated, so the next access to any of them faults. A compressed page is freed outright, since
// nothing needs its contents. See "Lazily freed memory" in kernel/memory/memory.md.
//
// Returns the pages newly marked in `lazy`, and the compressed pages freed in `compressed` and
// `compressedBytes`. Pages already lazily freed are left as they are and not counted.
PageRelease lazyFreeUserPages(UserTables &tables, void *address, size_t size);

// Takes back one lazily freed page that a write faulted on: the entry keeps its frame and contents,
// loses its mark, and is given `permissions` and `cache`, the mapping's. False if the entry is not
// a lazily freed page.
bool takeBackLazyUserPage(const UserTables &tables, void *address, MemoryPermissions permissions,
                          MemoryCache cache);

// Shows one lazily freed page that a read or fetch faulted on: the entry is made present, with
// `permissions` and `cache` but read-only, and stays lazily freed, so reads see what the page holds
// without taking it back and the first write still faults. Does nothing to an entry that is not a
// lazily freed page the processor cannot use.
void showLazyUserPage(const UserTables &tables, void *address, MemoryPermissions permissions,
                      MemoryCache cache);

// Frees lazily freed pages in [address, address + size), in address order, until `wanted` have
// gone: each entry is removed, the run's translations invalidated, and the frames freed, so the
// next touch of each produces a zero page. Returns how many were freed, in `lazy`, and sets
// `stopped` to the address after the last page examined, or the end of the range if the walk
// reached it.
PageRelease dropLazyUserPages(UserTables &tables, void *address, size_t size, size_t wanted,
                              uintptr_t &stopped);

// Loads an address space on this processor if it is not already loaded, and names it in the control
// block. Its translations are tagged, so those this processor cached when it last ran the address
// space are used again unless one has been invalidated since, or its tag has been given to another.
// Kernel pages are global and unaffected. See kernel/memory/memory.md#address-space-tags.
void switchAddressSpace(UserTables &tables);

// Maps one page, building any missing tables above it. The entry must not already be present.
// Returns the number of tables built, which callers cannot determine themselves.
PageTableChange mapUserPage(const UserTables &tables, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache);

// Replaces an existing entry with a private copy of its page, marks the copy as owned by this
// address space, and invalidates the old translation. Ownership is a separate bit from write
// permission so vmarProtect can make a copied page read-only without it looking shared again.
void remapCopiedUserPage(UserTables &tables, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache);

// Changes the permissions of every present page in a mapped range. Pages not yet produced by a
// demand mapping are skipped, as are missing tables at every level; such pages get their
// permissions from the mapping record when they fault.
// kNoAccess keeps the physical page in a software-only entry, and a later call restores it with
// `cache`.
//
// Shared pages in a copy-on-write mapping stay read-only even if `permissions` allows writing, so
// the first write still faults and copies.
void protectUserPages(UserTables &tables, void *address, size_t size, MemoryPermissions permissions,
                      MemoryCache cache, bool copyOnWrite);

// Physical buddy allocator. An order requests 2^order contiguous pages aligned to
// that size, up to 4 MB. Larger orders panic. `limit` is enforced per region;
// regions split at 4 GB to support that DMA boundary. Zeroing occurs after the
// block leaves the allocator lock.
constexpr unsigned kMaxAllocationOrder = 10;
constexpr physaddr_t kNoAddressLimit = ~physaddr_t{0};

physaddr_t allocatePages(unsigned order, bool zeroed, physaddr_t limit = kNoAddressLimit);
physaddr_t allocatePage(bool zeroed);

// The same, returning zero rather than throwing when there is no memory, for the kernel heap:
// throwing allocates the exception from the heap.
physaddr_t tryAllocatePages(unsigned order, bool zeroed, physaddr_t limit = kNoAddressLimit);

// A block of 2^order pages, aligned to its size, whose pages are each freed on their own by
// freePage. Zero, rather than throwing, when no block that large is free (or only the reserve is
// left), so a caller that merely prefers contiguous pages can ask for fewer.
physaddr_t allocateSplitPages(unsigned order, bool zeroed, physaddr_t limit = kNoAddressLimit);

// Makes each page of a block of 2^order pages from allocatePages one freePage frees on its own, as
// allocateSplitPages does, for a caller that cannot use a smaller block.
void splitPages(physaddr_t address, unsigned order);

// Physical pages held back from ordinary requests for code that frees memory. See
// kernel/memory/memory.md.
//
// Freeing memory can itself allocate: ending a process runs destructors, which may need a list node
// or a slab before they can release a gigabyte. These allocations happen when memory is already
// exhausted, since an out-of-memory kill only happens after an allocation has failed, and a failure
// there would throw out of a destructor (typically an intrusive_ptr going out of scope) and
// terminate.
//
// So the last pages are reserved for threads inside a Region. Only code that frees more than it
// allocates belongs in one.
//
// Regions nest and belong to the thread, not the processor; they run at passive level and can be
// preempted. An allocation from an interrupt or DPC is charged to the interrupted thread, so one
// that lands inside another thread's teardown can use the reserve. That window is a few
// instructions wide and costs at most the pages the interrupt requested.
class MemoryReserve {
public:
  class Region : private boost::noncopyable {
  public:
    Region();
    ~Region();
  };

  // Whether the running code may use the reserve. Only the physical allocator asks.
  static bool available();
};

// Free pages, and total pages described by the page database. Neither takes the allocator's lock;
// see their definitions.
uint64_t freePageCount();
uint64_t totalPageCount();

// Pages reserved at boot, which never return to the allocator. Part of totalPageCount.
uint64_t reservedPageCount();

// Pages held by the file cache; of those, the dirty ones, which stay until the pager collects them;
// and the rest, which is what a sweep can reclaim from.
uint64_t cachedPageCount();
uint64_t dirtyPageCount();
uint64_t cleanCachedPageCount();

// Pages the machine has or can have back at once, which the pressure level is judged by: free
// pages, the clean cache, and lazily freed pages, less any shortage being simulated.
uint64_t availablePageCount();

// Pages programs have lazily freed (vmarLazyFree) that the kernel has not yet taken: memory it can
// have back at any moment, so the pressure level counts it as available, like the cache. See
// "Lazily freed memory" in kernel/memory/memory.md.
uint64_t lazyPageCount();

// Pages the kernel holds for one use, or for all of them. Pool commits are counted by commitPages;
// pages taken from the allocator directly are counted by whoever takes them, with countKernelPages.
// Pages reserved at boot (the kernel image, the page database) are not included.
uint64_t kernelPageCount(KernelUse use);
uint64_t kernelPageCount();
void countKernelPages(KernelUse use, int64_t pages);

// A run of RAM the page database describes.
struct PhysicalRange {
  physaddr_t start;
  uint64_t size;
};

// The page database's runs: the RAM the memory map gave, split at 4 GB, in the order the machine
// described it. Fills up to `capacity` and returns how many there are. Fixed after boot.
size_t physicalRanges(PhysicalRange *into, size_t capacity);

// Whether the page database knows about an address, and therefore whether the direct map reaches
// it. The direct map does not distinguish RAM from holes, so check this before converting a
// physical address that did not come from the allocator into a pointer.
bool isPhysicalMemory(physaddr_t address);

// Whether any page of [address, address + size) is memory the kernel uses: memory the allocator
// manages (free, allocated, or not yet published), pages reserved at boot for the kernel's own use
// (its image, the page database, the boot archive, the kept log), or firmware memory the kernel
// runs (boot::withholdFirmwareRange). False for a range made only of the other holes in the memory
// map (device memory, or memory firmware keeps, such as an integrated GPU's carve-out) and of RAM
// published as a device (markDevicePages). None of this changes once user space starts, so the
// answer needs no lock and cannot go stale. A range that wraps past the top of the address space
// counts as kernel memory.
bool containsKernelMemory(physaddr_t address, size_t size);

// Frees the block starting at `address`, whatever its order; the size was recorded at that address
// when the block was allocated.
//
// An address that is not the start of an allocated block is a kernel bug, so this panics rather
// than throwing.
void freePage(physaddr_t address);

// Kernel-half mappings, shared by every address space. These edit the loaded tables; the functions
// above edit a set of tables by physical address.
void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache = MemoryCache::kWriteBack);

void unmapPage(void *address, bool freePage);

// Unmaps one page without invalidating the TLB and returns its frame. The caller must invalidate
// before freeing the page, which lets a range invalidate once rather than per page. Returns zero
// for a page that was reserved but not mapped, which is normal for a partially committed
// reservation.
physaddr_t detachPage(void *address);

// Unmaps a run of pages with one invalidation for the whole run. Reserved but unmapped pages are
// skipped, so a reservation can be freed without knowing which parts were committed.
//
// Returns how many pages were actually unmapped.
size_t unmapPageRange(void *address, size_t pages, bool freePages);

// Invalidates a translation, or all translations if no address is given, on every processor. On
// x86-64 this is an IPI that busy-waits for every processor, so it is not cheap.
void invalidateTlb(void *address = nullptr);

// Invalidates a run of addresses at once. Above a threshold it flushes everything instead.
void invalidateTlbRange(void *address, size_t pages);

// Drops this processor's own translation of one page, for a fault that finds the entry already
// allowing the access because it gained a permission since the processor cached it. x86-64 drops a
// translation when it faults through it, so this does nothing there; aarch64 may keep it and fault
// again, so this invalidates it on this processor alone, which no other processor waits for.
void dropStaleTranslation(void *address);

// The same for user addresses in one address space. On x86-64 only the processors running it now
// are interrupted: any other that still holds its translations finds, when it next loads the
// address space, that it missed an invalidation, and drops them then. On aarch64 the invalidation
// is broadcast, for the address space's ASID alone. Kernel addresses must use the two above.
void invalidateUserTlb(UserTables &tables, void *address = nullptr);
void invalidateUserTlbRange(UserTables &tables, void *address, size_t pages);

// Makes CPU writes visible outside the cache hierarchy, or discards cached copies after an
// external writer has finished. Each architecture supplies the maintenance its coherency model
// requires.
void writebackDataCache(const void *address, size_t size);
void invalidateDataCache(void *address, size_t size);

// Writes the cache lines covering a range out to memory, so a reset that keeps memory's contents
// but not the caches' still finds what was stored. Needed on both architectures, unlike
// writebackDataCache: x86-64 keeps devices coherent with its caches, but a reset discards them.
// CLFLUSH, DC CVAC.
void writeBackToMemory(const void *address, size_t size);

// Makes instructions the kernel wrote through `address` (an alias of the memory, such as the direct
// map) visible to instruction fetch through every other alias, on every processor. For
// processWriteMemory, which writes another process's code; a process writing its own code does its
// own maintenance.
void synchronizeInstructions(const void *address, size_t size);

// Moves every processor off `tables` and onto `replacement` before the tables are freed. A
// processor still using freed tables would fault on its next instruction, and again while pushing
// the fault frame. Translations a processor has cached stay, under a tag no other address space is
// given before they are invalidated.
void abandonAddressSpace(UserTables &tables, UserTables &replacement);

// Loads a root alone: with no tag, and dropping what was cached under that. For boot and panics.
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
