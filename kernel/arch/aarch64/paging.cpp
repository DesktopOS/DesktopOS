/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Paging
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/boot.h>
#include <arch/hyp.h>
#include <arch/pte.h>
#include <cstring>
#include <kernel/boot.h>
#include <kernel/commandline.h>
#include <kernel/compress.h>
#include <kernel/debug.h>
#include <kernel/device.h>
#include <kernel/guest_blocks.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/spinlock.h>
#include <kernel/user_tables.h>
#include <kernel/user_walk.h>

// AArch64 kernel and user page tables. Walks use the direct map; TTBR1 supplies the kernel
// root independently of user roots. Inner-shareable TLBI broadcasts invalidations, a user address's
// by its address space's ASID, with barriers batched over ranges. Replacing a valid translation
// requires break-before-make: remove and invalidate the old mapping before installing the new one.

namespace desktop::kernel {

namespace {
size_t dataCacheLineSize() {
  uint64_t cacheType;
  asm volatile("mrs %0, ctr_el0" : "=r"(cacheType));
  return size_t{4} << ((cacheType >> 16) & 0xf);
}

template <typename Operation>
void forEachDataCacheLine(const void *address, size_t size, Operation operation) {
  if (!size) {
    return;
  }

  auto firstAddress = reinterpret_cast<uintptr_t>(address);
  assert(size - 1 <= UINTPTR_MAX - firstAddress);
  const auto lineSize = dataCacheLineSize();
  auto line = firstAddress & ~(lineSize - 1);
  const auto lastLine = (firstAddress + size - 1) & ~(lineSize - 1);

  while (true) {
    operation(line);
    if (line == lastLine) {
      break;
    }
    line += lineSize;
  }
}
} // namespace

void writebackDataCache(const void *address, size_t size) {
  forEachDataCacheLine(address, size, [](uintptr_t line) {
    asm volatile("dc cvac, %0" : : "r"(line) : "memory");
  });
  asm volatile("dsb sy" ::: "memory");
}

// Cleaning to the point of coherency is the same operation: past it is memory.
void writeBackToMemory(const void *address, size_t size) { writebackDataCache(address, size); }

void invalidateDataCache(void *address, size_t size) {
  forEachDataCacheLine(address, size, [](uintptr_t line) {
    asm volatile("dc civac, %0" : : "r"(line) : "memory");
  });
  asm volatile("dsb sy" ::: "memory");
}

// Cleaned to the point of unification by the alias written, then the whole instruction cache
// invalidated rather than by address: an instruction cache may be indexed by virtual address, and
// the program fetches through its own mapping, not this one. Rare enough (a debugger setting a
// breakpoint) that the broad invalidation costs nothing that matters.
void synchronizeInstructions(const void *address, size_t size) {
  forEachDataCacheLine(address, size, [](uintptr_t line) {
    asm volatile("dc cvau, %0" : : "r"(line) : "memory");
  });
  asm volatile("dsb ish\n"
               "ic ialluis\n"
               "dsb ish\n"
               "isb" ::
                   : "memory");
}

// Above this many pages, invalidateTlbRange flushes everything instead of invalidating each
// address. Same value as the x86-64 port.
static constexpr size_t kTlbFlushThreshold = 33;

namespace boot {
// The kernel's translation root once archPrepareKernelAddressSpace has built it. Declared here
// rather than next to KernelRoot because processors being started need it.
physaddr_t KernelRootPhysical;
} // namespace boot

// Publish the entry with a single volatile store. Callers invalidate prior translations.
// New valid kernel mappings need dsb ishst and isb before execution can rely on them;
// user mappings receive context synchronization on return to EL0. Replacing a live mapping
// still requires the caller's break-before-make sequence.
void Pte::update(Pte pte) {
  *const_cast<volatile uint64_t *>(&mAsInt) = pte.mAsInt;

  if (pte.present() && !pte.user()) {
    asm volatile("dsb ishst\n"
                 "isb" ::
                     : "memory");
    return;
  }

  asm volatile("dsb ishst" ::: "memory");
}

bool AccessesRecorded = false;

// Read first, since most entries a sweep passes were cleared by the last one. No barrier: nothing
// waits for the processor to see the entry cleared.
bool Pte::takeAccessed() {
  constexpr uint64_t kAccessFlag = uint64_t{1} << 10;
  assert(recordsAccesses());
  return (__atomic_load_n(&mAsInt, __ATOMIC_RELAXED) & kAccessFlag) &&
         (__atomic_fetch_and(&mAsInt, ~kAccessFlag, __ATOMIC_RELAXED) & kAccessFlag);
}

// With the barriers update makes after a store of the same kind.
bool Pte::install(Pte expected, Pte pte) {
  if (!__atomic_compare_exchange_n(&mAsInt, &expected.mAsInt, pte.mAsInt, false, __ATOMIC_SEQ_CST,
                                   __ATOMIC_SEQ_CST)) {
    return false;
  }

  if (pte.present() && !pte.user()) {
    asm volatile("dsb ishst\n"
                 "isb" ::
                     : "memory");
    return true;
  }

  asm volatile("dsb ishst" ::: "memory");
  return true;
}

// What a TLBI by address takes: the page number in bits 43:0. Masked because a kernel address's
// high bits would otherwise fill bits 47:44, where a processor with FEAT_TTL expects the entry's
// granule and level, and one told the wrong ones need not invalidate anything.
static constexpr uint64_t tlbiPage(uintptr_t address) {
  return (address >> 12) & ((uint64_t{1} << 44) - 1);
}
static_assert(tlbiPage(0xffffffff80001000) == 0xffffff80001);

// TLBI's inner-shareable variants broadcast to every processor in hardware, so there is no
// equivalent of the x86-64 shootdown IPI here.
//
// vaae1is (all ASIDs) rather than vae1is, because kernel mappings are global and carry no ASID.
void invalidateTlb(void *address) {
  if (address) {
    asm volatile("dsb ishst\n"
                 "tlbi vaae1is, %0\n"
                 "dsb ish\n"
                 "isb" ::"r"(tlbiPage(reinterpret_cast<uintptr_t>(address)))
                 : "memory");
    return;
  }

  asm volatile("dsb ishst\n"
               "tlbi vmalle1is\n"
               "dsb ish\n"
               "isb" ::
                   : "memory");
}

// Invalidates a range of addresses. The invalidation is broadcast by the instruction, so the saving
// over one call per page is the barriers, which are issued once per call.
//
// Uses the same flush-everything threshold as the x86-64 port.
void invalidateTlbRange(void *address, size_t pages) {
  if (!pages) {
    return;
  }

  if (pages > kTlbFlushThreshold) {
    invalidateTlb();
    return;
  }

  asm volatile("dsb ishst" ::: "memory");

  for (size_t i = 0; i < pages; ++i) {
    asm volatile(
        "tlbi vaae1is, %0" ::"r"(tlbiPage(reinterpret_cast<uintptr_t>(address) + i * kPageSize)));
  }

  asm volatile("dsb ish\n"
               "isb" ::
                   : "memory");
}

// The outer-shareable TLBIs, which a Mac's GPU takes part in. Named by their encodings, since the
// assembler wants Armv8.4 for them, and only used where SharedTlbDevice says they are there. By
// address, one page at a time: the range forms count in the processor's own page size, which is not
// the GPU's. The barriers are the full system's, which the GPU is in whatever domain it is not.
void invalidateSharedTlb(uint32_t space, uint64_t address, uint64_t size) {
  auto tag = uint64_t{space} << 48;
  asm volatile("dsb sy" ::: "memory");
  if (!size) {
    asm volatile("sys #0, c8, c1, #2, %0" ::"r"(tag)); // tlbi aside1os
  }
  for (uint64_t at = 0; at < size; at += kSharedTlbPage) {
    asm volatile("sys #0, c8, c1, #1, %0" ::"r"(tag | tlbiPage(address + at))); // tlbi vae1os
  }
  asm volatile("dsb sy\n"
               "isb" ::
                   : "memory");
}

// The non-shareable TLBI, which waits for this processor alone rather than every processor in the
// domain.
void dropStaleTranslation(void *address) {
  asm volatile("dsb nshst\n"
               "tlbi vaae1, %0\n"
               "dsb nsh\n"
               "isb" ::"r"(tlbiPage(reinterpret_cast<uintptr_t>(address)))
               : "memory");
}

namespace {
// The machine's ASIDs. The lock is taken from switchAddressSpace, which has interrupts masked and
// may hold the scheduler's lock.
constinit AsidAllocator Asids;
Spinlock AsidLock{"address space tags", Irql::kIpi};

constexpr unsigned kTtbrAsidShift = 48;
constexpr uint64_t kTtbrRoot = 0x0000fffffffff000;

// Invalidates user translations: `operations` issues the TLBIs, given the ASID where each takes it.
//
// The ASID is read after the barrier, so after the entries' updates have completed. If a processor
// is giving the address space another at that moment and this reads the old one, the processor's
// walks under the new one, which start after its own barrier, find the entries updated. The same
// holds for an address space being loaded for the first time, so until one is there is nothing to
// invalidate.
template <typename Operations> void invalidateUser(UserTables &tables, Operations operations) {
  assert(!tables.guest);
  asm volatile("dsb ishst" ::: "memory");

  auto context = tables.tag.context.load(std::memory_order_relaxed);
  if (!context && !tables.tag.system) {
    return;
  }

  operations(uint64_t{AsidAllocator::asid(context)} << kTtbrAsidShift);
  asm volatile("dsb ish\n"
               "isb" ::
                   : "memory");
}

// The guests' VMIDs, as ASIDs are processes'. Zero is the kernel's, which EL1 runs under whether or
// not stage 2 is on. A guest's is given when it first runs and taken back when it is destroyed,
// after EL2 has invalidated what any processor cached under it, so one never given out has nothing
// cached.
constinit uint64_t Vmids[(1 << 16) / 64];
Spinlock VmidLock{"guest VMIDs", Irql::kDispatch};

constexpr unsigned kVttbrVmidShift = 48;

// The table EL2 starts a guest's walk from: the one below the root's first entry, since a guest's
// addresses have fewer bits than one level 0 entry covers (hypDescription).
physaddr_t guestStart(const UserTables &tables) {
  return static_cast<Pte *>(physicalAddressToVirtual(tables.root))[0].physicalAddress();
}

// Invalidates a guest's translations through EL2, which alone may: `count` pages, `page(i)` giving
// each one's address, or all of them if `count` is zero. As invalidateUser does, reads the VMID
// after the barrier, so a guest given one meanwhile walks its tables after the entries' updates.
template <typename Page> void invalidateGuest(UserTables &tables, size_t count, Page page) {
  asm volatile("dsb ishst" ::: "memory");

  auto context = tables.tag.context.load(std::memory_order_relaxed);
  if (!context) {
    return;
  }

  auto translation = guestStart(tables) | (context << kVttbrVmidShift);
  if (!count || (count > kTlbFlushThreshold)) {
    hypCall(HypCall::kInvalidate, translation, 0);
    return;
  }

  // The list is in this processor's HypProcessor, so the thread stays on it until EL2 has read it.
  for (size_t done = 0; done < count;) {
    InterruptProtection::Region protection(std::max(getIrql(), Irql::kDispatch));
    auto &processor = hypProcessor();
    auto batch = std::min(count - done, HypProcessor::kMostPages);
    for (size_t i = 0; i < batch; ++i) {
      processor.pages[i] = page(done + i) / kPageSize;
    }
    hypCall(HypCall::kInvalidate, translation, batch);
    done += batch;
  }
}

// Invalidates a list of addresses that need not be consecutive.
//
// No threshold: the caller chose these addresses, so flushing everything would discard translations
// it did not ask about.
void invalidateUserTlbPages(UserTables &tables, const uintptr_t *pages, size_t count) {
  if (!count) {
    return;
  }

  if (tables.guest) {
    invalidateGuest(tables, count, [&](size_t i) { return pages[i]; });
    return;
  }

  invalidateUser(tables, [&](uint64_t asid) {
    for (size_t i = 0; i < count; ++i) {
      asm volatile("tlbi vae1is, %0" ::"r"(asid | tlbiPage(pages[i])));
    }
  });
}
} // namespace

// Everything under an ASID, the walk caches included, or one address's translation.
void invalidateUserTlb(UserTables &tables, void *address) {
  if (address) {
    invalidateUserTlbRange(tables, address, 1);
    return;
  }

  if (tables.guest) {
    invalidateGuest(tables, 0, [](size_t) { return uintptr_t{0}; });
    return;
  }

  invalidateUser(tables, [](uint64_t asid) { asm volatile("tlbi aside1is, %0" ::"r"(asid)); });
}

void invalidateUserTlbRange(UserTables &tables, void *address, size_t pages) {
  if (!pages) {
    return;
  }

  if (pages > kTlbFlushThreshold) {
    invalidateUserTlb(tables);
    return;
  }

  if (tables.guest) {
    invalidateGuest(tables, pages,
                    [&](size_t i) { return reinterpret_cast<uintptr_t>(address) + i * kPageSize; });
    return;
  }

  invalidateUser(tables, [&](uint64_t asid) {
    for (size_t i = 0; i < pages; ++i) {
      asm volatile("tlbi vae1is, %0" ::"r"(
          asid | tlbiPage(reinterpret_cast<uintptr_t>(address) + i * kPageSize)));
    }
  });
}

// Everything this processor holds, whatever its ASID.
void invalidateLocalTlb() {
  asm volatile("dsb nshst\n"
               "tlbi vmalle1\n"
               "dsb nsh\n"
               "isb" ::
                   : "memory");
}

namespace {
// Levels are numbered as in the x86-64 port (1 is the leaf, 4 the root) so kernel/memory/ can use
// the same numbers on both. ARM numbers the other way (0 at the root), so portable level L is ARM
// level 4 - L, and its index bits start at 12 + 9 * (L - 1).
constexpr unsigned indexAt(uintptr_t address, int level) {
  return (address >> (12 + 9 * (level - 1))) & 0x1ff;
}

// High-half addresses translate through TTBR1, the kernel's root, which is written once. Everything
// else is a process's, through TTBR0.
bool isKernelAddress(const void *address) { return reinterpret_cast<intptr_t>(address) < 0; }

// The table an entry points at, through the direct map. There is no recursive self map: with TTBR1
// the kernel's tables are not in each address space's root, and the direct map reaches any table.
Pte *tableBelow(const Pte *entry) {
  return static_cast<Pte *>(physicalAddressToVirtual(entry->physicalAddress()));
}

// The kernel's root table. It changes exactly once: boot builds a complete one alongside the block
// descriptors start.S came up on, and switches to it while still running from the old one.
//
// This corresponds to the x86-64 port repointing its self map, for the same reason: the kernel
// image cannot be remapped page by page underneath the code doing the remapping.
Pte *KernelRoot = KernelPageDirectory;

Pte *rootTable(const void *address) {
  if (isKernelAddress(address)) {
    return KernelRoot;
  }

  return static_cast<Pte *>(physicalAddressToVirtual(currentPageDirectory()));
}
} // namespace

// Walks to the entry at `level`, or returns null if an intermediate table is missing. Unlike the
// x86-64 version, which computes an address in the self map, this must walk; callers that want the
// path created use reservePte.
Pte *getPte(void *address, int level) {
  assert((level >= 1) && (level <= 4));

  auto addr = reinterpret_cast<uintptr_t>(address);
  auto table = rootTable(address);

  for (int current = 4; current > level; --current) {
    auto entry = &table[indexAt(addr, current)];
    if (!entry->table()) {
      return nullptr;
    }

    table = tableBelow(entry);
  }

  return &table[indexAt(addr, level)];
}

// Creates the path down to `address` and marks the leaf reserved.
//
// Intermediate entries use the ordinary constructor even though a table descriptor ignores most of
// it: bits 11:2 (attribute index, access permissions, shareability, access flag) are ignored for
// tables, and the table execute-never bits are at 59 and 60 rather than 53 and 54. So everything
// written is either the address, the two table bits, or ignored. Access is restricted at the leaf.
bool reservePte(void *address) {
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto kernel = isKernelAddress(address);
  auto table = rootTable(address);

  for (int level = 4; level > 1; --level) {
    auto entry = &table[indexAt(addr, level)];

    // Installed only if no other processor made the table meanwhile, as on x86_64: the pool
    // reserves blocks outside its lock, and a second store would cut off the first table and the
    // entries already written into it.
    auto seen = *entry;
    if (!seen.present()) {
      auto page = tryAllocatePages(0, true);
      if (!page) {
        return false;
      }
      auto next = Pte(Pte::Type::kPhysical, page, MemoryPermissions::kReadWriteExecute);
      if (!entry->install(seen, kernel ? next.global(true) : next.user(true))) {
        freePage(page);
      } else if (kernel) {
        countKernelPages(KernelUse::kTables, 1);
      }
    } else if (!seen.table()) {
      // A block descriptor where a table was expected. Splitting it while running from it would
      // violate break-before-make, so boot builds the final tables separately (see
      // archPrepareKernelAddressSpace).
      panic("Page table entry is a block");
    }

    table = tableBelow(entry);
  }

  auto pte = &table[indexAt(addr, 1)];
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kReserved));
  return true;
}

void freePte(void *address) {
  auto pte = getPte(address, 1);
  assert(pte && pte->reserved());

  pte->update(Pte(Pte::Type::kInvalid));
}

// No TLB maintenance needed: table walks may not cache invalid entries, so a just-reserved address
// has no stale translation. Removing a mapping does need it, which is why unmapPage invalidates.
void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache) {
  auto pte = getPte(address, 1);
  assert(pte && pte->reserved());

  auto entry = Pte(Pte::Type::kPhysical, physical, permissions, cache);
  pte->update(isKernelAddress(address) ? entry.global(true) : entry.user(true));
}

physaddr_t detachPage(void *address) {
  auto pte = getPte(address, 1);
  assert(pte && (pte->present() || pte->reserved()));

  if (!pte->present()) {
    return 0;
  }

  auto physical = pte->physicalAddress();
  pte->update(Pte(Pte::Type::kReserved));
  return physical;
}

// Unmaps and invalidates one page. Physical page zero is never allocated, so a zero from detachPage
// means the page was reserved but not mapped, with nothing to invalidate or free.
void unmapPage(void *address, bool shouldFreePage) {
  auto physical = detachPage(address);
  if (!physical) {
    return;
  }

  invalidateTlb(address);

  if (shouldFreePage) {
    freePage(physical);
  }
}

// Creates an empty process translation root.
//
// Nothing of the kernel's is copied in: the kernel translates through TTBR1, so this root only
// describes the low half. (On x86-64 both halves share one set of tables, so the upper half must be
// shared and the self map repointed.)
physaddr_t createUserAddressSpace() { return allocatePage(true); }

// The root, which only software walks, and the table below its first entry, where EL2 starts. That
// one stays until the guest is destroyed (freeUserTables), and both are the kGuestTablePages its
// creation charges for.
physaddr_t createGuestTables() {
  auto root = allocatePage(true);
  physaddr_t start;
  try {
    start = allocatePage(true);
  } catch (...) {
    freePage(root);
    throw;
  }

  static_cast<Pte *>(physicalAddressToVirtual(root))[0].update(
      Pte(Pte::Type::kPhysical, start, MemoryPermissions::kReadWriteExecute).user(true));
  return root;
}

uint64_t guestTranslation(UserTables &tables) {
  assert(tables.guest);

  auto context = tables.tag.context.load(std::memory_order_relaxed);
  if (!context) {
    Spinlock::Region lock(VmidLock);
    context = tables.tag.context.load(std::memory_order_relaxed);
    if (!context) {
      auto limit = hypDescription().wideVmids ? (1u << 16) : (1u << 8);
      for (unsigned vmid = 1; vmid < limit; ++vmid) {
        auto &word = Vmids[vmid / 64];
        auto bit = uint64_t{1} << (vmid % 64);
        if (!(word & bit)) {
          word |= bit;
          context = vmid;
          break;
        }
      }
      if (!context) {
        return 0;
      }
      tables.tag.context.store(context, std::memory_order_relaxed);
    }

    // Given out before EL2 walks the tables under it; see invalidateGuest.
    asm volatile("dsb ish" ::: "memory");
  }

  return guestStart(tables) | (context << kVttbrVmidShift);
}

// Walks `root` to the leaf covering `address` through the direct map, or returns null if an
// intermediate table is missing.
Pte *findUserPte(physaddr_t root, const void *address) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);

  auto addr = reinterpret_cast<uintptr_t>(address);
  auto table = static_cast<Pte *>(physicalAddressToVirtual(root));

  for (int level = 4; level > 1; --level) {
    auto entry = &table[indexAt(addr, level)];
    if (!entry->table()) {
      return nullptr;
    }

    table = tableBelow(entry);
  }

  return &table[indexAt(addr, 1)];
}

// A leaf mapping `physical` for a process, or for a guest, whose entries are EL2's
// (Pte::guestPage).
Pte userLeaf(const UserTables &tables, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache) {
  return tables.guest ? Pte::guestPage(physical, permissions, cache)
                      : Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true);
}

// Before a page, or a block, whose contents the kernel or the monitor wrote is mapped into a guest.
// A guest reads its memory uncached until it turns its translation on, so what was written through
// the caches has to have reached memory, and its instruction fetches must not find what the page
// held before. A process's accesses are cacheable, and coherent with every other. Device memory is
// not in the direct map, and nothing wrote it through the caches.
void prepareUserPage(const UserTables &tables, physaddr_t physical, size_t size,
                     MemoryPermissions permissions) {
  if (!tables.guest || !isPhysicalMemory(physical)) {
    return;
  }
  writebackDataCache(physicalAddressToVirtual(physical), size);
  if ((permissions == MemoryPermissions::kReadExecute) ||
      (permissions == MemoryPermissions::kReadWriteExecute)) {
    synchronizeInstructions(physicalAddressToVirtual(physical), size);
  }
}

// Walks down to the entry at `target`, the level of a leaf, creating missing tables and counting
// them in `built`.
//
// Intermediate entries are marked user-accessible even though ARM does not require it: table
// permission bits can only restrict, so the leaf decides. Setting it keeps this walk the same as
// the x86-64 one, which requires the bit at every level.
static Pte *buildUserEntry(const UserTables &tables, uintptr_t address, int target,
                           uint64_t &built) {
  assert(address < kUserAddressLimit);

  auto table = static_cast<Pte *>(physicalAddressToVirtual(tables.root));
  for (int level = 4; level > target; --level) {
    auto entry = &table[indexAt(address, level)];

    if (!entry->present()) {
      entry->update(
          Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute)
              .user(true));
      ++built;
    }

    assert(entry->table() && entry->user());
    table = tableBelow(entry);
  }

  return &table[indexAt(address, target)];
}

PageTableChange mapUserPage(const UserTables &tables, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  uint64_t built = 0;
  auto pte = buildUserEntry(tables, reinterpret_cast<uintptr_t>(address), 1, built);

  // Must be invalid, not just non-present: protected and compressed pages are both invalid to the
  // hardware but still refer to something the kernel owns, and mapping over them would lose it.
  assert(pte->invalid());

  // No TLB maintenance: table walks may not cache invalid entries.
  prepareUserPage(tables, physical, kPageSize, permissions);
  pte->update(userLeaf(tables, physical, permissions, cache));
  return {1, built};
}

PageTableChange mapGuestBlock(const UserTables &tables, uintptr_t address, physaddr_t physical,
                              MemoryPermissions permissions, MemoryCache cache) {
  assert(tables.guest && !(address % kMediumPageSize));

  uint64_t built = 0;
  auto entry = buildUserEntry(tables, address, 2, built);
  assert(entry->invalid());
  prepareUserPage(tables, physical, kMediumPageSize, permissions);
  entry->update(Pte::guestMediumPage(physical, permissions, cache));
  return {kBlockPages, built};
}

// Replaces a live entry with a different page, for copy-on-write. mapUserPage refuses to overwrite
// a live entry to catch double mappings; this is the one case where replacing is intended.
//
// Uses break-before-make: writing one valid entry over another is a misprogrammed translation (a
// processor may cache both and use either), so the old entry is invalidated first.
void remapCopiedUserPage(UserTables &tables, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  auto pte = findUserPte(tables.root, address);
  assert(pte && pte->present());

  pte->update(Pte(Pte::Type::kInvalid));
  invalidateUserTlb(tables, address);

  prepareUserPage(tables, physical, kPageSize, permissions);
  pte->update(userLeaf(tables, physical, permissions, cache).copied(true));
}

static MemoryPermissions effectivePermissions(MemoryPermissions permissions, bool copyOnWrite,
                                              bool copied) {
  if (!copyOnWrite || copied) {
    return permissions;
  }

  switch (permissions) {
  case MemoryPermissions::kReadWrite:
    return MemoryPermissions::kRead;
  case MemoryPermissions::kReadWriteExecute:
    return MemoryPermissions::kReadExecute;
  default:
    return permissions;
  }
}

void protectUserPages(UserTables &tables, void *address, size_t size, MemoryPermissions permissions,
                      MemoryCache cache, bool copyOnWrite) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  // The first and last entries broken, which is all the invalidation needs to cover.
  auto first = end;
  uintptr_t last = 0;

  // Break every live entry before making its replacement. Protected entries are already invalid and
  // were invalidated when they became protected.
  //
  // Compressed pages are skipped by both passes: they stay compressed while access is refused and
  // are restored on first touch after the protection is lifted.
  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    if (!pte.present()) {
      return;
    }

    pte.update(
        Pte(Pte::Type::kProtected, pte.physicalAddress()).copied(pte.copied()).lazy(pte.lazy()));
    first = std::min(first, at);
    last = at;
  });

  if (first < end) {
    invalidateUserTlbRange(tables, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
  }

  if (permissions == MemoryPermissions::kNoAccess) {
    return;
  }

  // Invalid-to-valid needs no further maintenance: table walks may not cache invalid entries, and
  // every live entry was invalidated above.
  //
  // A lazily freed page stays protected whatever the protection allows, so its first access still
  // faults: a write to take it back, a read to show it.
  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t) {
    if (!pte.protectedPage() || pte.lazy()) {
      return;
    }

    auto copied = pte.copied();
    auto applied = effectivePermissions(permissions, copyOnWrite, copied);
    pte.update(userLeaf(tables, pte.physicalAddress(), applied, cache).copied(copied));
  });
}

PageTableChange allocateUserPages(const UserTables &tables, void *address, size_t size,
                                  MemoryPermissions permissions) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageTableChange change = {};

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);

    // A segment can start partway into a page the previous segment already backed; reuse that page
    // rather than mapping over its contents.
    //
    // Asks whether the entry is in use rather than whether it is present: a protected or
    // compressed page is in use with no frame mapped. Neither can occur yet (the kernel's loader is
    // the only caller and runs first), but the right question is whether the address is taken.
    auto existing = findUserPte(tables.root, page);
    if (existing && !existing->invalid()) {
      continue;
    }

    auto mapped =
        mapUserPage(tables, page, allocatePage(true), permissions, MemoryCache::kWriteBack);
    change.pages += mapped.pages;
    change.tables += mapped.tables;
  }

  return change;
}

namespace {
// Which pages in a range this address space owns and must free.
enum class Ownership {
  kNone,   // every one of them belongs to a pageset
  kAll,    // every one of them was produced here
  kCopied, // both, and the entry's copied bit says which
};

// Batch invalidations to amortize barriers. Count detached pages, not empty addresses.
// Keep storage bounded and allocation-free so teardown can run during memory exhaustion.
constexpr size_t kReleaseBatch = 32;

// Unmaps a range and frees the pages this address space owns. The three callers below differ only
// in ownership, which is checked per page because a copy-on-write range can contain both kinds.
PageRelease releaseUserPages(UserTables &tables, void *address, size_t size, Ownership ownership) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // Entries unmapped but not yet invalidated, and the frames among them to free. Separate arrays
  // because a copy-on-write range unmaps pages it does not own.
  uintptr_t taken[kReleaseBatch];
  physaddr_t owing[kReleaseBatch];
  size_t takenCount = 0;
  size_t owingCount = 0;

  // Free a page only after invalidating it. The free list is shared, so a page freed while a stale
  // TLB entry still names it could be reallocated and zeroed under a processor still using it.
  auto retire = [&]() {
    invalidateUserTlbPages(tables, taken, takenCount);

    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    takenCount = 0;
    owingCount = 0;
  };

  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    // Unmapping a range that was never mapped is allowed: the C library frees on paths where it
    // cannot know whether the mapping survived.
    if (!pte.present() && !pte.protectedPage() && !pte.compressed()) {
      return;
    }

    // A compressed page has no frame and is not resident, so it is counted separately and its block
    // freed here. The entry was already invalid, so there is nothing to invalidate.
    if (pte.compressed()) {
      auto handle = pte.compressedHandle();
      pte.update(Pte(Pte::Type::kInvalid));
      ++released.compressed;
      released.compressedBytes += compressedBlockBytes(handle);
      releaseCompressedPage(handle);
      return;
    }

    // A lazily freed page is owned, but counted in neither the resident nor the private pages, so
    // it is reported apart.
    auto owned =
        (ownership == Ownership::kAll) || ((ownership == Ownership::kCopied) && pte.copied());
    if (pte.lazy()) {
      ++released.lazy;
    } else {
      released.owned += owned ? 1 : 0;
      ++released.pages;
    }

    auto physical = pte.physicalAddress();
    pte.update(Pte(Pte::Type::kInvalid));

    taken[takenCount++] = at;
    if (owned) {
      owing[owingCount++] = physical;
    }

    if (takenCount == kReleaseBatch) {
      retire();
    }
  });

  retire();
  return released;
}
} // namespace

PageRelease freeUserPages(UserTables &tables, void *address, size_t size) {
  return releaseUserPages(tables, address, size, Ownership::kAll);
}

// Unmaps one page, but only if the entry still refers to `physical`.
//
// Matched by frame because, between a pageset giving up the page and this call, a fault may have
// mapped a different page at the same address, which must stay. Returns false if the entry does not
// refer to this frame, which is normal for a mapping that never touched the page.
//
// The frame is not freed; the caller owns it.
// Removes the entry if it still refers to `physical`, leaving the caller to invalidate it.
static bool clearUserPageIf(physaddr_t root, void *address, physaddr_t physical) {
  auto pte = findUserPte(root, address);
  if (!pte || (!pte->present() && !pte->protectedPage())) {
    return false;
  }

  // Checked explicitly: a compressed entry has no frame, and physicalAddress() would return its
  // handle.
  if (pte->compressed()) {
    return false;
  }

  if (pte->physicalAddress() != physical) {
    return false;
  }

  pte->update(Pte(Pte::Type::kInvalid));
  return true;
}

bool unmapUserPageIf(UserTables &tables, void *address, physaddr_t physical) {
  if (!clearUserPageIf(tables.root, address, physical)) {
    return false;
  }

  invalidateUserTlb(tables, address);
  return true;
}

size_t unmapUserPagesIf(UserTables &tables, void *address, const physaddr_t *frames, size_t count) {
  size_t removed = 0;
  size_t first = count;
  size_t last = 0;
  for (size_t index = 0; index < count; ++index) {
    if (frames[index] &&
        clearUserPageIf(tables.root, addPtr(address, index * kPageSize), frames[index])) {
      ++removed;
      first = std::min(first, index);
      last = index;
    }
  }

  if (removed) {
    invalidateUserTlbRange(tables, addPtr(address, first * kPageSize), last - first + 1);
  }
  return removed;
}

bool protectUserPageIf(UserTables &tables, void *address, physaddr_t physical) {
  auto pte = findUserPte(tables.root, address);

  // Checked explicitly because physicalAddress() must not be called on a compressed entry, and a
  // compressed page is not "nothing mapped".
  if (!pte || pte->compressed() || !pte->present() || (pte->physicalAddress() != physical)) {
    return false;
  }

  // A copied page belongs to this address space and is not written back, so it is never
  // write-protected.
  if (pte->copied() || !pte->writable()) {
    return false;
  }

  // Break-before-make, as for every live entry replacement here. Reducing permissions without it is
  // architecturally allowed, but the invalid window costs at most one resolvable fault and keeps
  // this consistent with the rest of the file.
  auto replacement = Pte(*pte).readOnly();
  pte->update(Pte(Pte::Type::kInvalid));
  invalidateUserTlb(tables, address);

  pte->update(replacement);
  return true;
}

// The sweep's four operations on an entry follow. See kernel/include/kernel/compress.h for why none
// of them invalidates the TLB and why reattaching rebuilds the entry rather than restoring a saved
// one.
//
// nextUserPage returns the first address in [from, limit) whose entry refers to something (a page,
// a kNoAccess page, or a compressed page), or `limit` if there is none.
//
// Missing tables are skipped whole, so sweeping an address space costs one lookup per mapped page
// rather than one per possible address. Otherwise a process with a few megabytes mapped 100 MB up
// would be walked from the bottom every time.
uintptr_t nextUserPage(physaddr_t root, uintptr_t from, uintptr_t limit) {
  auto at = alignUp(from, kPageSize);

  while (at < limit) {
    auto table = static_cast<Pte *>(physicalAddressToVirtual(root));
    auto missing = false;

    for (int level = 4; level > 1; --level) {
      auto entry = &table[indexAt(at, level)];
      if (!entry->table()) {
        // Skip everything this entry could cover: 512^(level - 1) pages.
        auto span = uintptr_t{kPageSize} << (9 * (level - 1));
        at = alignUp(at + 1, span);
        missing = true;
        break;
      }

      table = tableBelow(entry);
    }

    if (missing) {
      continue;
    }

    // Scan the leaf table from the address's index instead of re-walking for each entry.
    auto index = indexAt(at, 1);
    for (; index < 512; ++index) {
      if (at >= limit) {
        return limit;
      }

      if (!table[index].invalid()) {
        return at;
      }

      at += kPageSize;
    }
  }

  return limit;
}

bool detachUserPage(physaddr_t root, void *address, physaddr_t frame) {
  auto pte = findUserPte(root, address);
  if (!pte || !pte->present() || (pte->physicalAddress() != frame)) {
    return false;
  }

  pte->update(Pte(Pte::Type::kInvalid));
  return true;
}

void reattachUserPage(const UserTables &tables, void *address, physaddr_t frame,
                      MemoryPermissions permissions, MemoryCache cache, bool copied,
                      bool incompressible) {
  auto pte = findUserPte(tables.root, address);
  assert(pte && pte->invalid());
  prepareUserPage(tables, frame, kPageSize, permissions);
  pte->update(
      userLeaf(tables, frame, permissions, cache).copied(copied).incompressible(incompressible));
}

void compressUserPage(physaddr_t root, void *address, CompressedHandle handle, bool copied) {
  auto pte = findUserPte(root, address);
  assert(pte && pte->invalid());
  pte->update(Pte::compressedPage(handle, copied));
}

void decompressUserPage(const UserTables &tables, void *address, physaddr_t physical,
                        MemoryPermissions permissions, MemoryCache cache, bool copied) {
  auto pte = findUserPte(tables.root, address);
  assert(pte && pte->compressed());
  prepareUserPage(tables, physical, kPageSize, permissions);
  pte->update(userLeaf(tables, physical, permissions, cache).copied(copied));
}

PageRelease unmapUserPages(UserTables &tables, void *address, size_t size) {
  return releaseUserPages(tables, address, size, Ownership::kNone);
}

PageRelease freeCopiedUserPages(UserTables &tables, void *address, size_t size) {
  return releaseUserPages(tables, address, size, Ownership::kCopied);
}

PageRelease lazyFreeUserPages(UserTables &tables, void *address, size_t size) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // The first and last entries made invalid, which is all the invalidation needs to cover.
  auto first = end;
  uintptr_t last = 0;

  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    // Nothing needs a compressed page's contents, so its block goes now. The entry was already
    // invalid, so there is nothing to invalidate.
    if (pte.compressed()) {
      auto handle = pte.compressedHandle();
      pte.update(Pte(Pte::Type::kInvalid));
      ++released.compressed;
      released.compressedBytes += compressedBlockBytes(handle);
      releaseCompressedPage(handle);
      return;
    }

    if ((!pte.present() && !pte.protectedPage()) || pte.lazy()) {
      return;
    }

    ++released.lazy;

    // A kNoAccess page is already invalid to the processor.
    if (pte.protectedPage()) {
      pte.update(Pte(pte).lazy(true));
      return;
    }

    // Invalid rather than read-only, so taking the page back is invalid-to-valid, which needs no
    // invalidation: a write would otherwise find a read-only translation in the TLB and have to
    // invalidate it before it could stop faulting.
    pte.update(Pte(Pte::Type::kProtected, pte.physicalAddress()).copied(pte.copied()).lazy(true));
    first = std::min(first, at);
    last = at;
  });

  // Before returning, so every access the program makes after the call faults. A write another of
  // its threads makes through a stale translation before this completes is a write to memory it is
  // freeing, and is lost if the page is taken.
  if (first < end) {
    invalidateUserTlbRange(tables, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
  }

  return released;
}

bool takeBackLazyUserPage(const UserTables &tables, void *address, MemoryPermissions permissions,
                          MemoryCache cache) {
  auto pte = findUserPte(tables.root, address);
  if (!pte || (!pte->present() && !pte->protectedPage()) || !pte->lazy()) {
    return false;
  }

  // An invalid entry made valid needs nothing more. One a read showed only gains write access, so
  // needs no break-before-make, but this processor's read-only translation of it is dropped, since
  // it would go on faulting. Another processor holding one faults on a write, finds the entry
  // allowing it, and drops its own (Vmar::fault).
  auto shown = pte->present();
  pte->update(userLeaf(tables, pte->physicalAddress(), permissions, cache));
  if (shown) {
    dropStaleTranslation(address);
  }
  return true;
}

void showLazyUserPage(const UserTables &tables, void *address, MemoryPermissions permissions,
                      MemoryCache cache) {
  auto pte = findUserPte(tables.root, address);
  if (!pte || !pte->protectedPage() || !pte->lazy()) {
    return;
  }

  // Invalid to valid, which needs no maintenance.
  pte->update(userLeaf(tables, pte->physicalAddress(), permissions, cache).readOnly().lazy(true));
}

PageRelease dropLazyUserPages(UserTables &tables, void *address, size_t size, size_t wanted,
                              uintptr_t &stopped) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};
  stopped = end;

  // As in releaseUserPages: a frame is freed only once no processor can still reach it.
  uintptr_t taken[kReleaseBatch];
  physaddr_t owing[kReleaseBatch];
  size_t takenCount = 0;
  size_t owingCount = 0;

  auto retire = [&]() {
    invalidateUserTlbPages(tables, taken, takenCount);
    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    released.lazy += owingCount;
    takenCount = 0;
    owingCount = 0;
  };

  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    if (released.lazy + owingCount >= wanted) {
      stopped = at;
      return false;
    }

    if (pte.compressed() || (!pte.present() && !pte.protectedPage()) || !pte.lazy()) {
      return true;
    }

    // A kNoAccess page has no translation to invalidate; it was invalidated when it was protected.
    if (pte.present()) {
      taken[takenCount++] = at;
    }

    owing[owingCount++] = pte.physicalAddress();
    pte.update(Pte(Pte::Type::kInvalid));
    if (owingCount == kReleaseBatch) {
      retire();
    }

    return true;
  });

  retire();
  return released;
}

PageRelease freeUserTables(UserTables &tables, void *address, size_t size) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // Tables detached from their parents and not yet freed. The walk caches may hold an entry above a
  // table, so each batch is freed after invalidating the whole address space: tlbi aside1is drops
  // the ASID's walk caches with its translations, where the last-level-only forms (vale1is,
  // vaale1is) would leave them.
  physaddr_t detached[kReleaseBatch];
  size_t count = 0;

  auto retire = [&]() {
    if (!count) {
      return;
    }

    invalidateUserTlb(tables);
    for (size_t i = 0; i < count; ++i) {
      freePage(detached[i]);
    }
    released.tables += count;
    count = 0;
  };

  walkUserRange(
      tables.root, start, end, [](Pte &, uintptr_t) {},
      [&](Pte &entry, Pte *table) {
        // A guest's tables keep the one EL2 starts from (createGuestTables).
        if (tables.guest && (&entry == static_cast<Pte *>(physicalAddressToVirtual(tables.root)))) {
          return;
        }

        // A table still mapping something stays: a release only frees what it unmapped. Its
        // children were offered first, so a table emptied of tables is empty here.
        for (unsigned i = 0; i < 512; ++i) {
          if (!table[i].invalid()) {
            return;
          }
        }

        detached[count++] = entry.physicalAddress();
        entry.update(Pte(Pte::Type::kInvalid));
        if (count == kReleaseBatch) {
          retire();
        }
      });

  retire();
  return released;
}

// Frees every table in a user address space and the pages they map. The kernel lives under TTBR1,
// so this root only describes the process. (On x86-64 the walk must stop at level 4 entry 256 to
// avoid freeing the kernel's tables.)
void destroyUserAddressSpace(physaddr_t root) {
  auto level0 = static_cast<Pte *>(physicalAddressToVirtual(root));

  for (unsigned index0 = 0; index0 < 512; ++index0) {
    if (!level0[index0].table()) {
      continue;
    }

    auto level1 = tableBelow(&level0[index0]);
    for (unsigned index1 = 0; index1 < 512; ++index1) {
      if (!level1[index1].table()) {
        continue;
      }

      auto level2 = tableBelow(&level1[index1]);
      for (unsigned index2 = 0; index2 < 512; ++index2) {
        if (!level2[index2].table()) {
          continue;
        }

        auto level3 = tableBelow(&level2[index2]);
        for (unsigned index3 = 0; index3 < 512; ++index3) {
          if (level3[index3].present() || level3[index3].protectedPage()) {
            freePage(level3[index3].physicalAddress());
          } else if (level3[index3].compressed()) {
            // The frame was freed when the page was compressed; only the block remains.
            releaseCompressedPage(level3[index3].compressedHandle());
          }
        }

        freePage(level2[index2].physicalAddress());
      }

      freePage(level1[index1].physicalAddress());
    }

    freePage(level0[index0].physicalAddress());
  }

  freePage(root);
}

namespace {
struct AbandonRequest {
  UserTables *tables;
  UserTables *replacement;
};

void abandonAddressSpaceWorker(void *context) {
  auto request = static_cast<const AbandonRequest *>(context);

  // Read the register rather than the control block's cached copy: a processor that has not yet run
  // the scheduler has never written the cached one, and startProcessors leaves the two out of sync
  // until it does.
  if (currentPageDirectory() != request->tables->root) {
    return;
  }

  switchAddressSpace(*request->replacement);

  // The process is about to be destroyed and the control block holds a raw pointer to it. Point it
  // at the system process, which this processor is now running in and which is never destroyed.
  currentPcb()->currentProcess = Process::system();
}
} // namespace

// Moves every processor off an address space that is about to be destroyed. A processor that last
// ran one of the dying process's threads keeps its TTBR0 until it switches threads, and would
// translate through freed (and soon zeroed) table pages. What processors cached of them stays under
// the ASID, which is given to another address space only after a rollover, when every processor
// invalidates its TLB before loading it.
//
// A guest's are never loaded there, and only its VMID needs taking back, after EL2 has invalidated
// what every processor cached under it.
void abandonAddressSpace(UserTables &tables, UserTables &replacement) {
  if (tables.guest) {
    if (auto context = tables.tag.context.exchange(0, std::memory_order_relaxed)) {
      hypCall(HypCall::kInvalidate, guestStart(tables) | (context << kVttbrVmidShift), 0);
      Spinlock::Region lock(VmidLock);
      Vmids[context / 64] &= ~(uint64_t{1} << (context % 64));
    }
    return;
  }

  AbandonRequest request{&tables, &replacement};
  ipiCall(abandonAddressSpaceWorker, &request);
}

// Loads TTBR0, the process half. TTBR1 is the kernel's and is written once, by
// archActivateKernelAddressSpace, so switching processes does not touch the kernel's mappings.
void switchPageTables(physaddr_t address) {
  asm volatile("msr ttbr0_el1, %0\n"
               "isb" ::"r"(address)
               : "memory");
}

// TTBR0 holds the ASID with the root, so one write changes both and nothing is cached under the
// wrong one.
//
// Interrupts are masked throughout, so that abandonAddressSpace's finds the tags, the control block
// and TTBR0 all naming one address space, and so that nothing this processor does comes between the
// context it records as active and loading it.
void switchAddressSpace(UserTables &tables) {
  uint64_t daif;
  asm volatile("mrs %0, daif\n"
               "msr daifset, #3"
               : "=r"(daif)::"memory");

  auto &block = *currentPcb();
  if ((block.pageDirectory != tables.root) || (currentPageDirectory() != tables.root)) {
    block.pageDirectory = tables.root;

    // The system address space's ASID is zero and stays so. This processor's last context stays
    // active meanwhile, so its ASID is kept for the likely return to it.
    uint64_t context = 0;
    if (!tables.tag.system) {
      context = Asids.reload(tables.tag, block.tags);
      if (!context) {
        AsidAllocator::Assigned assigned;
        {
          Spinlock::Region lock(AsidLock);
          assigned = Asids.assign(
              tables.tag, block.tags,
              [](unsigned i) -> ProcessorTags & { return pcb(static_cast<int>(i))->tags; },
              static_cast<unsigned>(processorCount()));
        }

        // The context just given out has to be visible to a processor invalidating this address
        // space before this one walks its tables; see invalidateUser.
        asm volatile("dsb ish" ::: "memory");
        if (assigned.flush) {
          invalidateLocalTlb();
        }
        context = assigned.context;
      }
    }

    switchPageTables(tables.root | (uint64_t{AsidAllocator::asid(context)} << kTtbrAsidShift));
  }

  asm volatile("msr daif, %0" ::"r"(daif) : "memory");
}

physaddr_t kernelPageDirectory() { return boot::KernelRootPhysical; }

physaddr_t currentPageDirectory() {
  physaddr_t address;
  asm volatile("mrs %0, ttbr0_el1" : "=r"(address));
  return address & kTtbrRoot;
}

namespace {
struct Window {
  physaddr_t start;
  uint64_t size;
};

// Written during boot, before anything maps what is in one.
constexpr size_t kMaxPostedWindows = 16;
Window PostedWindows[kMaxPostedWindows];
size_t PostedWindowCount;
} // namespace

bool isPosted(physaddr_t address) {
  for (size_t i = 0; i < PostedWindowCount; ++i) {
    if (address - PostedWindows[i].start < PostedWindows[i].size) {
      return true;
    }
  }
  return false;
}

void addPostedWindow(physaddr_t start, uint64_t size) {
  if (PostedWindowCount == kMaxPostedWindows) {
    panic("There are more PCI windows than the kernel keeps");
  }
  PostedWindows[PostedWindowCount++] = {start, size};
}

volatile uint8_t *mapDeviceRegisters(physaddr_t address, size_t size) {
  auto offset = address - Layout.earlyDevicesPhysical;
  if ((offset < kLargePageSize) && (size <= kLargePageSize - offset)) {
    return static_cast<volatile uint8_t *>(earlyDeviceAddress(address));
  }

  return static_cast<volatile uint8_t *>(
      mapIoSpace(address, size, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable));
}

namespace boot {
void initializeAddressSpaceTags() {
  // start.S asks for 16-bit ASIDs where the processor has them.
  uint64_t control;
  asm volatile("mrs %0, tcr_el1" : "=r"(control));
  auto most = (control & (uint64_t{1} << 36)) ? 0xffffu : 0xffu;

  // tlbtags= limits how many are used, for asking whether a fault needs them and for making them
  // run out, which otherwise takes hundreds or tens of thousands of address spaces.
  most = static_cast<unsigned>(std::min<uint64_t>(commandLineNumber("tlbtags", most), most));
  Asids.limit(most);
  reportPrintf("Address space tags: %u ASIDs", most);
}

// Nothing to reserve: the virt board keeps secondary cores off until a PSCI CPU_ON, so no
// trampoline is needed.
void archReserveBootPages() {}

// Builds the kernel's final address space alongside the one it is running in.
//
// start.S came up on 1 GB of Device memory at kLinkMappingBase and 2 MB blocks covering the image
// where it was linked, and placeKernel added more blocks where it moved the image. The image needs
// remapping page by page so each program header gets its own permissions, but a block cannot be
// split into a table while executing from it: break-before-make would invalidate the mapping of the
// code doing the invalidation.
//
// So a second root is built here and used for everything reserved or mapped from now on. The direct
// map is copied as is, the Device gigabyte is kept as a block at Layout.earlyDevices, and the
// image's slot is left empty for the program headers to fill.
void archPrepareKernelAddressSpace() {
  KernelRootPhysical = allocatePage(true);
  auto root = static_cast<Pte *>(physicalAddressToVirtual(KernelRootPhysical));

  auto directMapSlot = indexAt(Layout.directMap, 4);
  root[directMapSlot] = KernelPageDirectory[directMapSlot];
  if (indexAt(Layout.directMap, 3)) {
    root[directMapSlot + 1] = KernelPageDirectory[directMapSlot + 1];
  }

  auto levelOnePhysical = allocatePage(true);
  auto levelOne = static_cast<Pte *>(physicalAddressToVirtual(levelOnePhysical));
  levelOne[indexAt(Layout.earlyDevices, 3)] = KernelL1[indexAt(kLinkMappingBase, 3)];

  root[indexAt(Layout.earlyDevices, 4)] =
      Pte(Pte::Type::kPhysical, levelOnePhysical, MemoryPermissions::kReadWriteExecute)
          .global(true);

  // The root and the level one table. The tables start.S came up on are part of the image.
  countKernelPages(KernelUse::kTables, 2);
  KernelRoot = root;
}

// The new root maps this code at the address it is already running at, so replacing TTBR1
// underneath it is safe.
void archActivateKernelAddressSpace() {
  asm volatile("msr ttbr1_el1, %0\n"
               "isb" ::"r"(KernelRootPhysical)
               : "memory");

  invalidateTlb();
}
} // namespace boot
} // namespace desktop::kernel
