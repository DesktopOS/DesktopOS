/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Paging support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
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

// constinit for the same reason as the boot tables in memory/init.cpp: boot.asm uses them before
// any C++ runs (level 4 entry 510 points at DirectMap3 and CR3 at Initial4), so they must be
// statically initialized. A dynamic initializer would run later and wipe them.
//
// DirectMap3 is the level 3 table behind kDirectMapBase. It starts empty and is filled by
// initializeDirectMap once the memory map is known, so it stops at the end of RAM instead of
// mapping 512 GB.
constinit Pte DirectMap3[512] Aligned(kPageSize) = {};
constinit Pte KernelPageDirectory[512] Aligned(kPageSize) = {};
static constexpr int kTlbFlushThreshold = 33;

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

// Sent by invalidateUserTlb with no address: user translations are never global, so reloading cr3
// drops them all and keeps the kernel's.
static void invalidateTlbUserIpiWorker(void *) { invalidateLocalTlb(); }

static void invalidateTlbGlobalIpiWorker(void *context) {
  asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
               "%%rax, %%cr4" ::
                   : "rax");
}

// Sent to each processor by abandonAddressSpace. Tables are identified by physical address, as cr3
// holds them.
struct AbandonRequest {
  physaddr_t root;
  physaddr_t replacement;
};

static void abandonAddressSpaceIpiWorker(void *context) {
  auto request = static_cast<const AbandonRequest *>(context);

  // Read the register rather than the control block's cached copy: a processor that has not yet run
  // the scheduler has never written the cached one, and startProcessor leaves the two out of sync
  // until it does.
  if (currentPageDirectory() != request->root) {
    return;
  }

  switchPageTables(request->replacement);
  currentPcb()->pageDirectory = request->replacement;

  // The process is about to be destroyed and the control block holds a raw pointer to it. Point it
  // at the system process, which this processor is now running in and which is never destroyed.
  currentPcb()->currentProcess = Process::system();
}

void abandonAddressSpace(physaddr_t root, physaddr_t replacement) {
  AbandonRequest request{root, replacement};
  ipiCall(abandonAddressSpaceIpiWorker, &request);
}

void freePte(void *address) {
  auto pte = getPte(address, 1);
  assert(pte->reserved());

  pte->update(Pte(Pte::Type::kInvalid));
}

Pte *getPte(void *address, int level) {
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  constexpr uintptr_t kOffset1 = 0xffff800000000000;
  constexpr uintptr_t kOffset2 = kOffset1 + 0x4000000000;
  constexpr uintptr_t kOffset3 = kOffset2 + 0x20000000;
  constexpr uintptr_t kOffset4 = kOffset3 + 0x100000;
  constexpr uintptr_t kMask4 = 0xff8;
  constexpr uintptr_t kMask3 = kMask4 + 0x1ff000;
  constexpr uintptr_t kMask2 = kMask3 + 0x3fe00000;
  constexpr uintptr_t kMask1 = kMask2 + 0x7fc0000000;

  switch (level) {
  case 4:
    return reinterpret_cast<Pte *>(kOffset4 + ((addr >> 36) & kMask4));

  case 3:
    return reinterpret_cast<Pte *>(kOffset3 + ((addr >> 27) & kMask3));

  case 2:
    return reinterpret_cast<Pte *>(kOffset2 + ((addr >> 18) & kMask2));

  case 1:
    return reinterpret_cast<Pte *>(kOffset1 + ((addr >> 9) & kMask1));

  default:
    assert(false);
    return nullptr;
  }
}

void invalidateLocalTlb() {
  // Reload cr3 on the current processor. This does not invalidate global pages, which includes
  // everything in the direct map.
  asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
}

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

// The processors that may hold translations from `root`: those whose control block names it. A
// processor publishes the table there before loading cr3 (see Thread::selectThread), and loading
// cr3 is serializing. The fence orders the caller's entry update before the loads: so either a load
// sees the processor on `root`, or that processor's cr3 load, and every walk after it, follows the
// update.
static uint64_t processorsUsing(physaddr_t root) {
  std::atomic_thread_fence(std::memory_order_seq_cst);

  uint64_t targets = 0;
  for (unsigned i = 0; (i < processorCount()) && (i < 64); ++i) {
    auto *block = pcb(static_cast<int>(i));
    if (block && (__atomic_load_n(&block->pageDirectory, __ATOMIC_RELAXED) == root)) {
      targets |= uint64_t{1} << i;
    }
  }
  return targets;
}

void invalidateUserTlb(physaddr_t root, void *address) {
  assert(!address || (reinterpret_cast<uintptr_t>(address) < kUserAddressLimit));

  if (processorCount() == 0) {
    invalidateLocalTlb();
    return;
  }

  if (address) {
    ipiCallProcessors(processorsUsing(root), invalidateTlbAddressIpiWorker, address);
  } else {
    ipiCallProcessors(processorsUsing(root), invalidateTlbUserIpiWorker);
  }
}

void invalidateUserTlbRange(physaddr_t root, void *address, size_t pages) {
  if (!pages) {
    return;
  }

  if ((pages > kTlbFlushThreshold) || (processorCount() == 0)) {
    invalidateUserTlb(root);
    return;
  }

  InvalidateRangeRequest request{address, pages};
  ipiCallProcessors(processorsUsing(root), invalidateTlbRangeIpiWorker, &request);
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
  level4[256] = Pte(Pte::Type::kPhysical, root, MemoryPermissions::kReadWriteExecute);
  return root;
}

physaddr_t userPhysicalAddress(physaddr_t root, void *address) {
  auto pte = findUserPte(root, pageAlign(address));
  if (!pte || !pte->present()) {
    return 0;
  }

  return pte->physicalAddress() + pageOffset(reinterpret_cast<uintptr_t>(address));
}

Pte *findUserPte(physaddr_t root, void *address) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);

  auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));
  for (int level = 4; level > 1; --level) {
    auto entry = &table[tableIndex(address, level)];
    if (!entry->present()) {
      return nullptr;
    }

    table = tableBelow(entry);
  }

  return &table[tableIndex(address, 1)];
}

PageTableChange mapUserPage(physaddr_t root, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  uint64_t tables = 0;
  auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));

  // Walk down to the level 1 table, creating missing tables. Intermediate entries are permissive:
  // the leaf restricts access, and an intermediate entry can only remove permissions.
  for (int level = 4; level > 1; --level) {
    auto entry = &table[tableIndex(address, level)];

    if (!entry->present()) {
      entry->update(
          Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute)
              .user(true));
      ++tables;
    }

    assert(entry->user());
    table = tableBelow(entry);
  }

  auto pte = &table[tableIndex(address, 1)];

  // Must be invalid, not just non-present: protected and compressed pages are both invalid to the
  // hardware but still refer to something the kernel owns, and mapping over them would lose it.
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true));
  return {1, tables};
}

void remapCopiedUserPage(physaddr_t root, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  // No tables are built: the entry exists, so every table above it does too.
  auto pte = findUserPte(root, address);
  assert(pte && pte->present());

  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true).copied(true));

  // Unlike a new mapping, this replaces one that may be cached on a processor running this address
  // space.
  invalidateUserTlb(root, address);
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

void protectUserPages(physaddr_t root, void *address, size_t size, MemoryPermissions permissions,
                      MemoryCache cache, bool copyOnWrite) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  // The first and last entries changed, which is all the invalidation needs to cover.
  auto first = end;
  uintptr_t last = 0;

  walkUserRange(root, start, end, [&](Pte &pte, uintptr_t at) {
    // Compressed pages are skipped: they stay compressed while access is refused and are restored
    // on first touch after the protection is lifted.
    if (!pte.present() && !pte.protectedPage()) {
      return;
    }

    auto physical = pte.physicalAddress();
    auto copied = pte.copied();
    first = std::min(first, at);
    last = at;

    if (permissions == MemoryPermissions::kNoAccess) {
      pte.update(Pte(Pte::Type::kProtected, physical).copied(copied));
      return;
    }

    auto applied = effectivePermissions(permissions, copyOnWrite, copied);
    pte.update(Pte(Pte::Type::kPhysical, physical, applied, cache).user(true).copied(copied));
  });

  if (first < end) {
    invalidateUserTlbRange(root, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
  }
}

PageTableChange allocateUserPages(physaddr_t root, void *address, size_t size,
                                  MemoryPermissions permissions) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageTableChange change = {};

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);

    // A segment can start partway into a page the previous segment already backed; reuse that page
    // rather than mapping over its contents.
    //
    // Checks the entry rather than userPhysicalAddress, which returns zero for protected and
    // compressed pages. Neither can occur yet (the kernel's loader is the only caller and runs
    // first), but the right question is whether the address is in use, not whether it has a frame.
    auto existing = findUserPte(root, page);
    if (existing && !existing->invalid()) {
      continue;
    }

    auto mapped = mapUserPage(root, page, allocatePage(true), permissions, MemoryCache::kWriteBack);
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

// Pages unmapped before invalidating them and freeing those owned. Bounded and allocation-free, so
// teardown can run when memory is exhausted; 32 consecutive pages stay under kTlbFlushThreshold, so
// a small release invalidates them with one shootdown rather than one per page.
constexpr size_t kReleaseBatch = 32;

// Unmaps a range and frees the pages this address space owns. The three callers below differ only
// in ownership, which is checked per page because a copy-on-write range can contain both kinds.
static PageRelease releaseUserPages(physaddr_t root, void *address, size_t size,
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
  auto retire = [&]() {
    if (!taken) {
      return;
    }

    invalidateUserTlbRange(root, reinterpret_cast<void *>(first), (last - first) / kPageSize + 1);
    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    taken = 0;
    owingCount = 0;
  };

  walkUserRange(root, start, end, [&](Pte &pte, uintptr_t at) {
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

    auto owned =
        (ownership == Ownership::kAll) || ((ownership == Ownership::kCopied) && pte.copied());
    released.owned += owned ? 1 : 0;

    auto physical = pte.physicalAddress();
    pte.update(Pte(Pte::Type::kInvalid));
    ++released.pages;

    if (!taken) {
      first = at;
    }
    last = at;
    ++taken;
    if (owned) {
      owing[owingCount++] = physical;
    }

    if (taken == kReleaseBatch) {
      retire();
    }
  });

  retire();
  return released;
}

PageRelease freeUserPages(physaddr_t root, void *address, size_t size) {
  return releaseUserPages(root, address, size, Ownership::kAll);
}

// Unmaps one page, but only if the entry still refers to `physical`.
//
// Matched by frame because, between a pageset giving up the page and this call, a fault may have
// mapped a different page at the same address, which must stay. Returns false if the entry does not
// refer to this frame, which is normal for a mapping that never touched the page.
//
// The frame is not freed; the caller owns it.
bool unmapUserPageIf(physaddr_t root, void *address, physaddr_t physical) {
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
  invalidateUserTlb(root, address);
  return true;
}

bool protectUserPageIf(physaddr_t root, void *address, physaddr_t physical) {
  auto pte = findUserPte(root, address);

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
  invalidateUserTlb(root, address);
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
      if (!entry->present()) {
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

void reattachUserPage(physaddr_t root, void *address, physaddr_t frame,
                      MemoryPermissions permissions, MemoryCache cache, bool copied) {
  auto pte = findUserPte(root, address);
  assert(pte && pte->invalid());
  pte->update(Pte(Pte::Type::kPhysical, frame, permissions, cache).user(true).copied(copied));
}

void compressUserPage(physaddr_t root, void *address, CompressedHandle handle, bool copied) {
  auto pte = findUserPte(root, address);
  assert(pte && pte->invalid());
  pte->update(Pte::compressedPage(handle, copied));
}

void decompressUserPage(physaddr_t root, void *address, physaddr_t physical,
                        MemoryPermissions permissions, MemoryCache cache, bool copied) {
  auto pte = findUserPte(root, address);
  assert(pte && pte->compressed());
  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true).copied(copied));
}

PageRelease unmapUserPages(physaddr_t root, void *address, size_t size) {
  return releaseUserPages(root, address, size, Ownership::kNone);
}

PageRelease freeUserTables(physaddr_t root, void *address, size_t size) {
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

    invalidateUserTlb(root);
    for (size_t i = 0; i < count; ++i) {
      freePage(detached[i]);
    }
    released.tables += count;
    count = 0;
  };

  walkUserRange(
      root, start, end, [](Pte &, uintptr_t) {},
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

PageRelease freeCopiedUserPages(physaddr_t root, void *address, size_t size) {
  return releaseUserPages(root, address, size, Ownership::kCopied);
}

bool copyFromUserAddressSpace(physaddr_t root, void *destination, const void *address,
                              size_t size) {
  // Check the whole range first, so a caller that gets false knows its buffer was not touched.
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  for (auto va = start; va < end; va += kPageSize) {
    if (!userPhysicalAddress(root, reinterpret_cast<void *>(va))) {
      return false;
    }
  }

  while (size) {
    auto physical = userPhysicalAddress(root, const_cast<void *>(address));
    auto chunk = std::min(size, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(address)));
    memcpy(destination, physicalAddressToVirtual(physical), chunk);

    destination = addPtr(destination, chunk);
    address = addPtr(address, chunk);
    size -= chunk;
  }

  return true;
}

bool copyToUserAddressSpace(physaddr_t root, void *address, const void *source, size_t size) {
  while (size) {
    auto physical = userPhysicalAddress(root, address);
    if (!physical) {
      return false;
    }

    // Stop at the end of each destination page, since consecutive user pages are not physically
    // consecutive.
    auto chunk = std::min(size, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(address)));
    memcpy(physicalAddressToVirtual(physical), source, chunk);

    address = addPtr(address, chunk);
    source = addPtr(source, chunk);
    size -= chunk;
  }

  return true;
}

// Frees an address space: every user page, every table leading to one, and the level 4 table. Only
// the lower half is walked; the upper half is the kernel's and is shared.
void destroyUserAddressSpace(physaddr_t root) {
  auto level4 = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));

  for (unsigned i4 = 0; i4 < 256; ++i4) {
    if (!level4[i4].present()) {
      continue;
    }

    auto level3 = tableBelow(&level4[i4]);
    for (unsigned i3 = 0; i3 < 512; ++i3) {
      if (!level3[i3].present()) {
        continue;
      }

      auto level2 = tableBelow(&level3[i3]);
      for (unsigned i2 = 0; i2 < 512; ++i2) {
        if (!level2[i2].present()) {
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
void reservePte(void *address) {
  for (int i = 4; i >= 2; --i) {
    auto pte = getPte(address, i);
    auto seen = *pte;
    if (seen.present()) {
      continue;
    }

    auto table = allocatePage(true);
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
}

// The memory clobber keeps the store publishing the table in the control block ahead of the load;
// processorsUsing relies on that order.
void switchPageTables(physaddr_t address) {
  asm volatile("mov %0, %%rax; mov %%rax, %%cr3" ::"r"(address) : "rax", "memory");
}

physaddr_t currentPageDirectory() {
  physaddr_t address;
  asm volatile("mov %%cr3, %0" : "=r"(address));
  return address;
}

void switchAddressSpace(physaddr_t pageDirectory) {
  if (currentPageDirectory() == pageDirectory) {
    return;
  }

  switchPageTables(pageDirectory);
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
