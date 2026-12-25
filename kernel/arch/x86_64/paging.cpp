/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Paging support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/guest_cpu.h>
#include <arch/pte.h>
#include <atomic>
#include <cstdio>
#include <kernel/boot.h>
#include <kernel/compress.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/runtime.h>

#include <kernel/address_space.h>
#include <kernel/guest_blocks.h>
#include <kernel/user_tables.h>
#include <kernel/user_walk.h>

namespace desktop::kernel {

void writebackDataCache(const void *, size_t) {}

void writeBackToMemory(const void *address, size_t size) {
  if (!size) {
    return;
  }

  // CLFLUSH's line size is CPUID leaf 1's EBX[15:8] times eight, which is 64 on every x86-64
  // processor made.
  constexpr uintptr_t kLine = 64;
  auto line = reinterpret_cast<uintptr_t>(address) & ~(kLine - 1);
  auto end = reinterpret_cast<uintptr_t>(address) + size;
  for (; line < end; line += kLine) {
    asm volatile("clflush %0" ::"m"(*reinterpret_cast<const char *>(line)) : "memory");
  }

  // CLFLUSH is ordered only against stores and other flushes; this waits for the lines to leave.
  asm volatile("mfence" ::: "memory");
}

// x86-64 keeps instruction fetch coherent with stores, through any alias.
void synchronizeInstructions(const void *, size_t) {}
void invalidateDataCache(void *, size_t) {}

// constinit for the same reason as the boot tables in memory/init.cpp: boot uses them before the
// static constructors run (placeKernel points level 4 entries at DirectMap3), so they must be
// statically initialized. A dynamic initializer would run later and wipe them.
//
// DirectMap3 is the two level 3 tables behind Layout.directMap. They start empty and are filled by
// initializeDirectMap once the memory map is known, so they stop at the end of RAM instead of
// mapping 512 GB.
alignas(kPageSize) constinit Pte DirectMap3[1024] = {};
alignas(kPageSize) constinit Pte KernelPageDirectory[512] = {};
static constexpr int kTlbFlushThreshold = 33;

// cr3 holds the root, the PCID its translations are tagged with, and, only when written, whether to
// keep the translations already under that PCID.
static constexpr uint64_t kCr3Root = 0x000ffffffffff000;
static constexpr uint64_t kCr3Keep = uint64_t{1} << 63;

static void invalidateTlbAddressIpiWorker(void *address) {
  asm volatile("invlpg (%0)" ::"r"(address));
}

// Sent to each processor by invalidateTlbRange. The addresses are consecutive, so a start and count
// suffice and fit on the sender's stack.
struct InvalidateRangeRequest {
  void *address;
  size_t pages;
};

static void invalidateTlbRangeIpiWorker(void *context) {
  auto request = static_cast<const InvalidateRangeRequest *>(context);

  for (size_t i = 0; i < request->pages; ++i) {
    asm volatile("invlpg (%0)" ::"r"(addPtr(request->address, i * kPageSize)));
  }
}

// Sent by invalidateUser to the processors running an address space. No pages means all of them.
struct InvalidateUserRequest {
  UserTables *tables;
  uint64_t generation;
  void *address;
  size_t pages;
};

static void invalidateUserTlbIpiWorker(void *context) {
  auto request = static_cast<const InvalidateUserRequest *>(context);
  auto &block = *currentPcb();

  // It has loaded another address space since it was chosen. invlpg would act on that one's
  // translations, and this one's are checked against the generation when it is loaded again.
  if (block.pageDirectory != request->tables->root) {
    return;
  }

  auto behind = block.tags.behind(request->generation);
  if (behind == ProcessorTags::CatchUp::kNothing) {
    return;
  }

  if ((behind == ProcessorTags::CatchUp::kPages) && request->pages) {
    for (size_t i = 0; i < request->pages; ++i) {
      asm volatile("invlpg (%0)" ::"r"(addPtr(request->address, i * kPageSize)));
    }
    block.tags.caughtUp(request->generation);
    return;
  }

  // Read before the flush, which then reflects every invalidation counted.
  auto latest = request->tables->tag.generation.load();
  invalidateLocalTlb();
  block.tags.caughtUp(latest);
}

static void invalidateTlbGlobalIpiWorker(void *context) {
  asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
               "%%rax, %%cr4" ::
                   : "rax");
}

// Sent to each processor by abandonAddressSpace.
struct AbandonRequest {
  UserTables *tables;
  UserTables *replacement;
};

static void abandonAddressSpaceIpiWorker(void *context) {
  auto request = static_cast<const AbandonRequest *>(context);

  // Read the register rather than the control block's cached copy: a processor that has not yet run
  // the scheduler has never written the cached one, and startProcessor leaves the two out of sync
  // until it does.
  if (currentPageDirectory() != request->tables->root) {
    return;
  }

  switchAddressSpace(*request->replacement);

  // The process is about to be destroyed and the control block holds a raw pointer to it. Point it
  // at the system process, which this processor is now running in and which is never destroyed.
  currentPcb()->currentProcess = Process::system();
}

void abandonAddressSpace(UserTables &tables, UserTables &replacement) {
  AbandonRequest request{&tables, &replacement};
  ipiCall(abandonAddressSpaceIpiWorker, &request);
}

void freePte(void *address) {
  auto pte = getPte(address, 1);
  assert(pte->reserved());

  pte->update(Pte(Pte::Type::kInvalid));
}

// The loaded address space's entry for `address` at `level`, through the recursive self map: level
// 4 slot Layout.selfMapSlot names the root itself, so indexing through it once, twice, three or
// four times reaches the leaf entries, the level 2, level 3 and level 4 tables. The slot is in the
// kernel half, so every address it makes is.
Pte *getPte(void *address, int level) {
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  const uintptr_t slot = Layout.selfMapSlot;
  const uintptr_t offset1 = 0xffff000000000000 | (slot << 39);
  const uintptr_t offset2 = offset1 | (slot << 30);
  const uintptr_t offset3 = offset2 | (slot << 21);
  const uintptr_t offset4 = offset3 | (slot << 12);
  constexpr uintptr_t kMask4 = 0xff8;
  constexpr uintptr_t kMask3 = kMask4 + 0x1ff000;
  constexpr uintptr_t kMask2 = kMask3 + 0x3fe00000;
  constexpr uintptr_t kMask1 = kMask2 + 0x7fc0000000;

  switch (level) {
  case 4:
    return reinterpret_cast<Pte *>(offset4 + ((addr >> 36) & kMask4));

  case 3:
    return reinterpret_cast<Pte *>(offset3 + ((addr >> 27) & kMask3));

  case 2:
    return reinterpret_cast<Pte *>(offset2 + ((addr >> 18) & kMask2));

  case 1:
    return reinterpret_cast<Pte *>(offset1 + ((addr >> 9) & kMask1));

  default:
    assert(false);
    return nullptr;
  }
}

void invalidateLocalTlb() {
  // Reload cr3 on the current processor, which reads without kCr3Keep. This invalidates everything
  // under the loaded PCID, and not global pages, which includes everything in the direct map.
  asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
}

// The processor already dropped the translation when it raised the fault.
void dropStaleTranslation(void *) {}

void invalidateTlb(void *address) {
  if (processorCount() == 0) {
    asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
                 "%%rax, %%cr4" ::
                     : "rax");
    return;
  }

  if (address) {
    ipiCall(invalidateTlbAddressIpiWorker, address);
  } else {
    ipiCall(invalidateTlbGlobalIpiWorker);
  }
}

// The processors running the address space at `root`: those whose control block names it. The
// caller has counted the invalidation, and a processor loading the address space names it here
// before it reads that count (switchAddressSpace), each with a full barrier between its two
// accesses: so either this sees the processor on `root`, or the processor sees the new count.
//
// So does a processor about to run a guest whose memory `root` is (Svm::run and Vmx::run).
// Interrupting it is enough: it leaves the guest to take the interrupt, and reads the count before
// it goes back.
static uint64_t processorsUsing(physaddr_t root) {
  uint64_t targets = 0;
  for (unsigned i = 0; (i < processorCount()) && (i < 64); ++i) {
    auto *block = pcb(static_cast<int>(i));
    if (block && ((__atomic_load_n(&block->pageDirectory, __ATOMIC_SEQ_CST) == root) ||
                  (block->guestTables.load() == root))) {
      targets |= uint64_t{1} << i;
    }
  }
  return targets;
}

// The processors not running the address space are not interrupted, idle ones among them, whatever
// they still hold of it.
static void invalidateUser(UserTables &tables, void *address, size_t pages) {
  assert(!pages || (reinterpret_cast<uintptr_t>(address) < kUserAddressLimit));

  // A full barrier after the entry updates, which a processor that reads this count then sees.
  auto generation = tables.tag.generation.fetch_add(1) + 1;

  if (processorCount() == 0) {
    invalidateLocalTlb();
    return;
  }

  InvalidateUserRequest request{&tables, generation, address, pages};
  ipiCallProcessors(processorsUsing(tables.root), invalidateUserTlbIpiWorker, &request);
}

void invalidateUserTlb(UserTables &tables, void *address) {
  invalidateUser(tables, address, address ? 1 : 0);
}

void invalidateUserTlbRange(UserTables &tables, void *address, size_t pages) {
  if (pages) {
    invalidateUser(tables, address, (pages > kTlbFlushThreshold) ? 0 : pages);
  }
}

void invalidateTlbRange(void *address, size_t pages) {
  if (!pages) {
    return;
  }

  // The IPI costs the same for one address or a thousand; only the handler's time changes. Above
  // the threshold, flushing everything is cheaper than walking the list.
  if (pages > kTlbFlushThreshold) {
    invalidateTlb();
    return;
  }

  if (processorCount() == 0) {
    for (size_t i = 0; i < pages; ++i) {
      asm volatile("invlpg (%0)" ::"r"(addPtr(address, i * kPageSize)));
    }

    return;
  }

  InvalidateRangeRequest request{address, pages};
  ipiCall(invalidateTlbRangeIpiWorker, &request);
}

void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache) {
  auto pte = getPte(address, 1);
  assert(pte->reserved());

  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true));
}

// The table one level down from `entry`, reached through the direct map.
static Pte *tableBelow(const Pte *entry) {
  return reinterpret_cast<Pte *>(physicalAddressToVirtual(entry->physicalAddress()));
}

// The index `address` selects at the given level, where level 4 is the top.
static constexpr unsigned tableIndex(const void *address, int level) {
  return (reinterpret_cast<uintptr_t>(address) >> (12 + 9 * (level - 1))) & 0x1ff;
}

physaddr_t createUserAddressSpace() {
  auto root = allocatePage(true);
  auto level4 = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));

  // Share the kernel half. The kernel image, pool and direct map are identical in every address
  // space and mapped global, so switching needs no invalidation for them.
  for (unsigned i = 256; i < 512; ++i) {
    level4[i] = KernelPageDirectory[i];
  }

  // Except the recursive self map, which must point at this table. Inheriting the kernel's would
  // make getPte edit the kernel's tables while this address space is loaded.
  level4[Layout.selfMapSlot] =
      Pte(Pte::Type::kPhysical, root, MemoryPermissions::kReadWriteExecute);
  return root;
}

// Nothing but what the guest is given: the processor walks these for the guest's accesses alone, as
// user accesses, which mapUserPage's entries allow at every level.
physaddr_t createGuestTables() { return allocatePage(true); }

Pte *findUserPte(physaddr_t root, const void *address) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);

  auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));
  for (int level = 4; level > 1; --level) {
    auto entry = &table[tableIndex(address, level)];
    if (!entry->table()) {
      return nullptr;
    }

    table = tableBelow(entry);
  }

  return &table[tableIndex(address, 1)];
}

uint8_t *monitorByte(uint64_t address) {
  if (address >= kUserAddressLimit) {
    return nullptr;
  }

  // Each entry is read once, since another processor can change it at any time.
  auto *at = reinterpret_cast<void *>(address);
  auto table = currentProcess()->addressSpace().tables().root;
  for (int level = 4;; --level) {
    auto *entries = reinterpret_cast<Pte *>(physicalAddressToVirtual(table));
    Pte entry;
    __atomic_load(&entries[tableIndex(at, level)], &entry, __ATOMIC_ACQUIRE);
    if (!entry.present()) {
      return nullptr;
    }

    auto physical = entry.physicalAddress();
    if (level > 1) {
      table = physical;
      continue;
    }
    if (!entry.user() || !entry.writable() || !isPhysicalMemory(physical)) {
      return nullptr;
    }
    return static_cast<uint8_t *>(physicalAddressToVirtual(physical + pageOffset(address)));
  }
}

// A leaf mapping `physical` into `tables`: in the host's format, or for a guest's memory on Intel's
// processors in that of their extended page tables, whose intermediate entries the host's are too.
static Pte userLeaf(const UserTables &tables, physaddr_t physical, MemoryPermissions permissions,
                    MemoryCache cache) {
  if (tables.guest && (guestExtension() == GuestExtension::kVmx)) {
    return Pte::eptPage(physical, permissions, cache);
  }
  return Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true);
}

// The entry at `target`, the level of a leaf, covering `address`, creating the missing tables above
// it and counting them in `built`. Intermediate entries are permissive: the leaf restricts access,
// and an intermediate entry can only remove permissions.
static Pte *buildUserEntry(const UserTables &tables, const void *address, int target,
                           uint64_t &built) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);

  auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(tables.root));
  for (int level = 4; level > target; --level) {
    auto entry = &table[tableIndex(address, level)];

    if (!entry->present()) {
      entry->update(
          Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute)
              .user(true));
      ++built;
    }

    assert(entry->table() && entry->user());
    table = tableBelow(entry);
  }

  return &table[tableIndex(address, target)];
}

PageTableChange mapUserPage(const UserTables &tables, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  uint64_t built = 0;
  auto pte = buildUserEntry(tables, address, 1, built);

  // Must be invalid, not just non-present: protected and compressed pages are both invalid to the
  // hardware but still refer to something the kernel owns, and mapping over them would lose it.
  assert(pte->invalid());
  pte->update(userLeaf(tables, physical, permissions, cache));
  return {1, built};
}

PageTableChange mapGuestBlock(const UserTables &tables, uintptr_t address, physaddr_t physical,
                              MemoryPermissions permissions, MemoryCache cache) {
  assert(tables.guest && !(address % kMediumPageSize));

  uint64_t built = 0;
  auto entry = buildUserEntry(tables, reinterpret_cast<void *>(address), 2, built);
  assert(entry->invalid());
  entry->update((guestExtension() == GuestExtension::kVmx)
                    ? Pte::eptMediumPage(physical, permissions, cache)
                    : Pte::mediumPage(physical, permissions, cache).user(true));
  return {kBlockPages, built};
}

void remapCopiedUserPage(UserTables &tables, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  // No tables are built: the entry exists, so every table above it does too.
  auto pte = findUserPte(tables.root, address);
  assert(pte && pte->present());

  pte->update(userLeaf(tables, physical, permissions, cache).copied(true));

  // Unlike a new mapping, this replaces one that may be cached on a processor running this address
  // space.
  invalidateUserTlb(tables, address);
}

// A copy-on-write mapping only allows writes to pages already copied from its pageset. The record
// still has write permission so a fault on a shared page can take the copy; the leaf stays
// read-only until then.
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

  // The first and last entries changed, which is all the invalidation needs to cover.
  auto first = end;
  uintptr_t last = 0;

  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    // Compressed pages are skipped: they stay compressed while access is refused and are restored
    // on first touch after the protection is lifted.
    if (!pte.present() && !pte.protectedPage()) {
      return;
    }

    auto physical = pte.physicalAddress();
    auto copied = pte.copied();
    auto lazy = pte.lazy();
    first = std::min(first, at);
    last = at;

    // A lazily freed page stays protected whatever the protection allows, so its first access still
    // faults: a write to take it back, a read to show it.
    if ((permissions == MemoryPermissions::kNoAccess) || lazy) {
      pte.update(Pte(Pte::Type::kProtected, physical).copied(copied).lazy(lazy));
      return;
    }

    auto applied = effectivePermissions(permissions, copyOnWrite, copied);
    pte.update(userLeaf(tables, physical, applied, cache).copied(copied));
  });

  if (first < end) {
    invalidateUserTlbRange(tables, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
  }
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

// Which pages in a range this address space owns and must free.
enum class Ownership {
  kNone,   // every one of them belongs to a pageset
  kAll,    // every one of them was produced here
  kCopied, // both, and the entry's copied bit says which
};

// Owned pages unmapped before invalidating them and freeing them. Bounded and allocation-free, so
// teardown can run when memory is exhausted; 32 consecutive pages stay under kTlbFlushThreshold, so
// a small release invalidates them with one shootdown rather than one per page.
constexpr size_t kReleaseBatch = 32;

// Unmaps a range and frees the pages this address space owns. The three callers below differ only
// in ownership, which is checked per page because a copy-on-write range can contain both kinds.
static PageRelease releaseUserPages(UserTables &tables, void *address, size_t size,
                                    Ownership ownership) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // The entries unmapped but not yet invalidated, as the first and last address, and the frames
  // among them to free.
  uintptr_t first = 0;
  uintptr_t last = 0;
  size_t taken = 0;
  physaddr_t owing[kReleaseBatch];
  size_t owingCount = 0;

  // Free a page only after invalidating it. The free list is shared, so a page freed while a stale
  // TLB entry still names it could be reallocated and zeroed under a processor still using it. Each
  // shootdown busy-waits for every processor running this address space, so a sparse batch, whose
  // span passes the threshold, becomes one full flush rather than one shootdown per page.
  //
  // Pages not owned fill no batch: their pageset frees them, and looks for them here first under
  // the address space's lock, which the caller holds until they are invalidated. The lock is held
  // for as long as the shootdowns take, and a guest's memory is gigabytes of such pages.
  auto retire = [&]() {
    if (!taken) {
      return;
    }

    invalidateUserTlbRange(tables, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    taken = 0;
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

    if (!taken) {
      first = at;
    }
    last = at;
    ++taken;
    if (owned) {
      owing[owingCount++] = physical;
    }

    if (owingCount == kReleaseBatch) {
      retire();
    }
  });

  retire();
  return released;
}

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

  pte->update(Pte(*pte).readOnly());
  invalidateUserTlb(tables, address);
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
    auto address = reinterpret_cast<void *>(at);
    auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));
    auto missing = false;

    for (int level = 4; level > 1; --level) {
      auto entry = &table[tableIndex(address, level)];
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
    for (auto index = tableIndex(address, 1); index < 512; ++index) {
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
  pte->update(userLeaf(tables, physical, permissions, cache).copied(copied));
}

PageRelease unmapUserPages(UserTables &tables, void *address, size_t size) {
  return releaseUserPages(tables, address, size, Ownership::kNone);
}

PageRelease freeUserTables(UserTables &tables, void *address, size_t size) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // Tables detached from their parents and not yet freed. A processor may have cached an entry
  // above a table (the paging-structure caches), and a walk through a cached entry would read a
  // freed table. Reloading cr3 drops those caches, as invlpg does only for the address it names,
  // so each batch is freed after one full user flush.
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

PageRelease freeCopiedUserPages(UserTables &tables, void *address, size_t size) {
  return releaseUserPages(tables, address, size, Ownership::kCopied);
}

PageRelease lazyFreeUserPages(UserTables &tables, void *address, size_t size) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // The first and last entries made read-only, which is all the invalidation needs to cover.
  auto first = end;
  uintptr_t last = 0;

  walkUserRange(tables.root, start, end, [&](Pte &pte, uintptr_t at) {
    // Nothing needs a compressed page's contents, so its block goes now. The entry was already
    // invalid to the processor, so there is nothing to invalidate.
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

    // Invalid rather than read-only, as on aarch64, where a read-only translation the TLB holds
    // would have to be invalidated when a write took the page back.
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

  // No invalidation: the entry was invalid, or, for a page a read showed, only gains write access.
  // Another processor still holding the read-only translation faults on a write, finds the entry
  // allowing it, and returns, and the fault drops that translation.
  pte->update(userLeaf(tables, pte->physicalAddress(), permissions, cache));
  return true;
}

void showLazyUserPage(const UserTables &tables, void *address, MemoryPermissions permissions,
                      MemoryCache cache) {
  auto pte = findUserPte(tables.root, address);
  if (!pte || !pte->protectedPage() || !pte->lazy()) {
    return;
  }

  // The entry was invalid, so nothing holds a translation of it.
  pte->update(userLeaf(tables, pte->physicalAddress(), permissions, cache).readOnly().lazy(true));
}

PageRelease dropLazyUserPages(UserTables &tables, void *address, size_t size, size_t wanted,
                              uintptr_t &stopped) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};
  stopped = end;

  // As in releaseUserPages: a frame is freed only once no processor can still reach it.
  uintptr_t first = 0;
  uintptr_t last = 0;
  physaddr_t owing[kReleaseBatch];
  size_t owingCount = 0;
  size_t invalidating = 0;

  auto retire = [&]() {
    if (invalidating) {
      invalidateUserTlbRange(tables, reinterpret_cast<void *>(first),
                             (last - first) / kPageSize + 1);
    }

    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    released.lazy += owingCount;
    owingCount = 0;
    invalidating = 0;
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
      if (!invalidating) {
        first = at;
      }
      last = at;
      ++invalidating;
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

// Frees an address space: every user page, every table leading to one, and the level 4 table. Only
// the lower half is walked; the upper half is the kernel's and is shared. A guest's has no pages
// left by now, in blocks or otherwise, since all it had were pagesets'.
void destroyUserAddressSpace(physaddr_t root) {
  auto level4 = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));

  for (unsigned i4 = 0; i4 < 256; ++i4) {
    if (!level4[i4].table()) {
      continue;
    }

    auto level3 = tableBelow(&level4[i4]);
    for (unsigned i3 = 0; i3 < 512; ++i3) {
      if (!level3[i3].table()) {
        continue;
      }

      auto level2 = tableBelow(&level3[i3]);
      for (unsigned i2 = 0; i2 < 512; ++i2) {
        if (!level2[i2].table()) {
          continue;
        }

        auto level1 = tableBelow(&level2[i2]);
        for (unsigned i1 = 0; i1 < 512; ++i1) {
          if (level1[i1].present() || level1[i1].protectedPage()) {
            freePage(level1[i1].physicalAddress());
          } else if (level1[i1].compressed()) {
            // The frame was freed when the page was compressed; only the block remains.
            releaseCompressedPage(level1[i1].compressedHandle());
          }
        }

        freePage(level2[i2].physicalAddress());
      }

      freePage(level3[i3].physicalAddress());
    }

    freePage(level4[i4].physicalAddress());
  }

  freePage(root);
}

// Page fault error code bits. The ones not tested below are named because the log message decodes
// them.
static constexpr uint64_t kFaultPresent = 1; // a protection violation rather than a missing page
static constexpr uint64_t kFaultWrite = 2;
static constexpr uint64_t kFaultUser = 4;
static constexpr uint64_t kFaultReserved = 8; // a malformed entry, which is always this kernel's
static constexpr uint64_t kFaultFetch = 16;

// Whether the address space might resolve this fault. A missing page inside a reservation is how
// pages are produced, and a refused write may be a copy-on-write page. Any other protection
// violation is an access the mapping forbids, and a reserved-bit fault is a malformed entry, which
// is a kernel bug.
static bool resolvable(uint64_t errorCode) {
  if (errorCode & kFaultReserved) {
    return false;
  }

  return !(errorCode & kFaultPresent) || (errorCode & kFaultWrite);
}

extern "C" void pageFaultHandler(TrapFrame *frame) {
  // Read cr2 before anything else can fault and overwrite it. Vector 14 is an interrupt gate for
  // this reason: with a trap gate, a scheduler interrupt during the register saves could run
  // another thread whose own fault would overwrite cr2.
  uintptr_t address;
  asm volatile("mov %%cr2, %0" : "=r"(address));

  // Then re-enable interrupts. A TLB shootdown busy-waits for every processor to acknowledge an
  // interrupt, so staying here with interrupts off would hang the sender.
  asm volatile("sti");

  auto *pointer = reinterpret_cast<void *>(address);

  // Why the address space refused, when a pager's failure is the reason.
  auto refusal = SystemCallError::kFault;

  if ((frame->cs & 3) && resolvable(frame->errorCode) && (address < kUserAddressLimit)) {
    // Exceptions must not leave the fault handler: nothing catches them on the way out, and
    // unwinding into a ring three rip with no unwind information would reach std::terminate and
    // bring the system down over one process running out of memory.
    try {
      auto result = currentProcess()->addressSpace().fault(pointer, frame->errorCode & kFaultWrite,
                                                           frame->errorCode & kFaultFetch);
      if (result.resolved) {
        return;
      }
      refusal = result.error;
    } catch (const std::exception &e) {
      reportPrintf("Page fault in process %llu at %p could not be resolved: %s",
                   static_cast<unsigned long long>(currentProcess()->getId()), pointer, e.what());
    }
  }

  // A ring three fault is the process's problem: offer it to the process's exception handlers, and
  // if none resumes the thread, report it and end the whole process (see terminateOrPanic for why
  // not just the thread) rather than the system.
  //
  // The report names what the address and the faulting instruction belong to, since a bare rip in
  // a library, or an address in a stack, says nothing without the process's layout.
  // tools/faults.py reads it; see library/loader.md.
  if (frame->cs & 3) {
    ExceptionReport exception{};
    exception.type = ExceptionType::kPageFault;
    exception.access = (frame->errorCode & kFaultFetch)   ? ExceptionAccess::kFetch
                       : (frame->errorCode & kFaultWrite) ? ExceptionAccess::kWrite
                                                          : ExceptionAccess::kRead;
    exception.pc = frame->rip;
    exception.address = address;
    exception.syndrome = (uint64_t{0x0e} << 32) | static_cast<uint32_t>(frame->errorCode);

    // A present page, or a mapping refusing the access, is a mapped address. Any other refusal
    // than a plain bad address is a pager's answer for the page.
    if ((frame->errorCode & kFaultPresent) || (refusal == SystemCallError::kAccessDenied)) {
      exception.flags = kExceptionMapped;
    } else if ((refusal != SystemCallError::kFault) && (refusal != SystemCallError::kSuccess)) {
      exception.flags = kExceptionMapped;
      exception.pagerError = static_cast<int32_t>(refusal);
    }

    // A copy that reports what it could not read goes on where it said to; see
    // exceptionSetRecovery.
    if (exception.pagerError && (exception.access != ExceptionAccess::kFetch)) {
      if (auto recovery = currentProcess()->faultRecovery(frame->rip)) {
        frame->rip = recovery;
        frame->rax = static_cast<uint64_t>(refusal);
        frame->rdx = address;
        return;
      }
    }

    if (currentThread()->raiseException(exception)) {
      return;
    }

    char touched[kVmarLabelLength + 32];
    char where[kVmarLabelLength + 32];
    currentProcess()->addressSpace().describe(address, touched, sizeof(touched));
    currentProcess()->addressSpace().describe(frame->rip, where, sizeof(where));

    reportPrintf("Page fault in process %llu (%s) at %p%s (rip %p%s,%s%s%s%s%s)",
                 static_cast<unsigned long long>(currentProcess()->getId()),
                 currentProcess()->getImageName().c_str(), pointer, touched,
                 reinterpret_cast<void *>(frame->rip), where,
                 (frame->errorCode & kFaultPresent) ? " protection" : " not present",
                 (frame->errorCode & kFaultWrite) ? " write" : " read",
                 (frame->errorCode & kFaultUser) ? " user" : " supervisor",
                 (frame->errorCode & kFaultReserved) ? " reserved" : "",
                 (frame->errorCode & kFaultFetch) ? " fetch" : "");

    currentProcess()->exit(exceptionExitCode(exception));
    terminateCurrentThread();
  }

  // Keep the fault details in the reason; panic output overwrites earlier console text.
  char message[64];
  snprintf(message, sizeof(message), "Page fault at %p (error %lx)", pointer, frame->errorCode);
  panic(message, frame);
}

void protectPages(void *start, size_t size, MemoryPermissions permissions) {
  auto pages = pagesInSpan(start, size);

  for (size_t i = 0; i < pages; ++i) {
    auto pte = getPte(addPtr(start, i * kPageSize), 1);
    assert(pte->present());

    Pte temp = *pte;
    temp.permissions(permissions);
    pte->update(temp);

    if (pages <= kTlbFlushThreshold) {
      invalidateTlb(addPtr(start, i * kPageSize));
    }
  }

  if (pages > kTlbFlushThreshold) {
    invalidateTlb();
  }
}

// The pool reserves blocks outside its lock, so two processors reserving blocks under one missing
// table both make it. Only one table is installed: a second store would cut off the first, and the
// entries already written into it, leaving that processor's pages unmapped where it expects them.
bool reservePte(void *address) {
  for (int i = 4; i >= 2; --i) {
    auto pte = getPte(address, i);
    auto seen = *pte;
    if (seen.present()) {
      continue;
    }

    auto table = tryAllocatePages(0, true);
    if (!table) {
      return false;
    }
    if (!pte->install(seen,
                      Pte(Pte::Type::kPhysical, table, MemoryPermissions::kReadWriteExecute))) {
      freePage(table);
      continue;
    }
    countKernelPages(KernelUse::kTables, 1);
  }

  auto pte = getPte(address, 1);
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kReserved));
  return true;
}

void switchPageTables(physaddr_t address) {
  asm volatile("mov %0, %%rax; mov %%rax, %%cr3" ::"r"(address) : "rax", "memory");
}

physaddr_t currentPageDirectory() {
  physaddr_t address;
  asm volatile("mov %%cr3, %0" : "=r"(address));
  return address & kCr3Root;
}

// With interrupts off, so that an invalidation's interrupt finds the control block, the tags and
// cr3 all naming one address space. Between naming it and loading it, invlpg would act on the
// address space being left, and the invalidation would be recorded as made.
void switchAddressSpace(UserTables &tables) {
  uint64_t flags;
  asm volatile("pushfq\n\t"
               "popq %0\n\t"
               "cli"
               : "=r"(flags)::"memory");

  auto &block = *currentPcb();
  if ((block.pageDirectory != tables.root) || (currentPageDirectory() != tables.root)) {
    // Named, then the count read, in that order; see processorsUsing.
    __atomic_exchange_n(&block.pageDirectory, tables.root, __ATOMIC_SEQ_CST);
    auto choice = block.tags.load(tables.tag.id, tables.tag.generation.load());
    switchPageTables(tables.root | choice.pcid | (choice.keep ? kCr3Keep : 0));
  }

  asm volatile("pushq %0\n\t"
               "popfq" ::"r"(flags)
               : "memory", "cc");
}

physaddr_t detachPage(void *address) {
  auto pte = getPte(address, 1);
  assert(pte->present() || pte->reserved());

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
} // namespace desktop::kernel
