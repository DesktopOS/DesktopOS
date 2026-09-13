/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/pte.h>
#include <cstdio>
#include <kernel/boot.h>
#include <kernel/compress.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>

#include <kernel/address_space.h>
#include <vector>

namespace desktop::kernel {

// constinit for the same reason as the boot tables in memory/init.cpp: these
// are reachable before any C++ runs -- boot.asm points level 4 entry 510 at
// DirectMap3 and CR3 at Initial4 -- so they must reach .bss by static
// initialization. A dynamic initializer would run afterwards and wipe them.
//
// DirectMap3 is the level 3 table behind kDirectMapBase. It is left empty
// here and filled by initializeDirectMap once the memory map is known, so
// that it stops at the end of RAM rather than mapping 512 GB of mostly
// nothing.
constinit Pte DirectMap3[512] Aligned(kPageSize) = {};
constinit Pte KernelPageDirectory[512] Aligned(kPageSize) = {};
static constexpr int kTlbFlushThreshold = 33;

static void invalidateTlbAddressIpiWorker(void *address) {
  asm volatile("invlpg (%0)" ::"r"(address));
}

// What invalidateTlbRange hands each processor. The addresses are consecutive, so a start and a
// count say as much as a list would and fit in a structure the sender can keep on its stack.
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

static void invalidateTlbGlobalIpiWorker(void *context) {
  asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
               "%%rax, %%cr4" ::
                   : "rax");
}

// What abandonAddressSpace hands each processor. Both tables are named by physical address because
// that is what cr3 holds and what the tables are known by everywhere below the address space
// object.
struct AbandonRequest {
  physaddr_t root;
  physaddr_t replacement;
};

static void abandonAddressSpaceIpiWorker(void *context) {
  auto request = static_cast<const AbandonRequest *>(context);

  // The register rather than the cached copy in the control block. A processor that has not yet run
  // the scheduler has never written the cached one, and startProcessor leaves the two disagreeing
  // until it does; what decides whether this processor is translating through the doomed tables is
  // the value the processor is actually using.
  if (currentPageDirectory() != request->root) {
    return;
  }

  switchPageTables(request->replacement);
  currentPcb()->pageDirectory = request->replacement;

  // The process is about to be taken apart, and the control block holds a bare pointer to it. The
  // system process is what this processor is running in now, and it is never collected.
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

void invalidateTlbRange(void *address, size_t pages) {
  if (!pages) {
    return;
  }

  // One address or a thousand, the interprocessor interrupt costs the same: what changes is how
  // long each processor spends in the handler. Past the threshold, flushing everything is less work
  // than walking the list.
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

  // Share the kernel half wholesale. The kernel image, the pool and the direct map are identical in
  // every address space and are mapped global, so nothing here needs shooting down on a switch.
  for (unsigned i = 256; i < 512; ++i) {
    level4[i] = KernelPageDirectory[i];
  }

  // Except the recursive self map, which by definition names the table it lives in. Inheriting the
  // kernel's copy would leave getPte editing the kernel's tables while this address space is
  // loaded, which is the opposite of what it is for.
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

  // Walk down to the level 1 table, creating any table that does not exist yet. Intermediate
  // entries are permissive: the leaf is what actually restricts the access, and an intermediate
  // entry can only ever remove permissions that a leaf below it grants.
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

  // Not merely "not present". A protected page and a compressed one are both invalid to the
  // hardware and both name something the kernel still owns, so mapping over either would lose it
  // silently -- which is exactly the mistake this assert exists to catch.
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true));
  return {1, tables};
}

void remapCopiedUserPage(physaddr_t root, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  // No walk that builds anything. The entry is already there, so every table above it is too, and
  // an address whose entry is missing is one this was called about by mistake.
  auto pte = findUserPte(root, address);
  assert(pte && pte->present());

  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true).copied(true));

  // Unlike a mapping made where there was none, this one contradicts something. The entry it
  // replaces was walked and may be cached on any processor, including ones that are not in this
  // address space now but were a moment ago.
  invalidateTlb(address);
}

// A copy-on-write mapping grants write only to pages already copied out of its pageset. The
// mapping record still carries write so that a fault on a shared page is allowed to take the copy;
// the leaf stays read-only until then.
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

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);
    auto pte = findUserPte(root, page);

    // A compressed page is skipped, and that is the answer rather than an omission: it stays
    // compressed while the record refuses access and comes back the first time the addresses are
    // touched after the protection is lifted. There is no entry to rewrite in between.
    if (!pte || (!pte->present() && !pte->protectedPage())) {
      continue;
    }

    auto physical = pte->physicalAddress();
    auto copied = pte->copied();

    if (permissions == MemoryPermissions::kNoAccess) {
      pte->update(Pte(Pte::Type::kProtected, physical).copied(copied));
      continue;
    }

    auto applied = effectivePermissions(permissions, copyOnWrite, copied);
    pte->update(Pte(Pte::Type::kPhysical, physical, applied, cache).user(true).copied(copied));
  }

  invalidateTlbRange(reinterpret_cast<void *>(start), (end - start) / kPageSize);
}

PageTableChange allocateUserPages(physaddr_t root, void *address, size_t size,
                                  MemoryPermissions permissions) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageTableChange change = {};

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);

    // A segment can begin part way into a page that the previous one already backed. Reusing that
    // page is the only correct answer: mapping a second one over it would discard what is there.
    //
    // Asked of the entry rather than of userPhysicalAddress, which answers zero for a page that is
    // there in a form with no frame -- a protected one, or a compressed one -- and would have this
    // map over it. Nothing reaches here with either today, the kernel's own loader being the only
    // caller and running before there is anything to protect or compress, but the question this
    // wants answered is whether the address is spoken for and not whether it has a frame.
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

// Which of the pages behind a range this address space owns and has to give back.
enum class Ownership {
  kNone,   // every one of them belongs to a pageset
  kAll,    // every one of them was produced here
  kCopied, // both, and the entry's copied bit says which
};

// Takes the entries down, and gives the pages back only if this address space is what owns them.
// The three callers below are the same walk and differ in that one question, which is asked beside
// the entry that decides it -- once per page, because a copy-on-write range is the case where two
// pages of one range can answer it differently.
static PageRelease releaseUserPages(physaddr_t root, void *address, size_t size,
                                    Ownership ownership) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);

  // Each address costs an interprocessor interrupt that busy-waits for every processor to answer,
  // so past a certain count one invalidation of everything is cheaper than one per page. The same
  // trade protectPages makes.
  bool batched = ((end - start) / kPageSize) > kTlbFlushThreshold;

  // A page goes back only once nothing can still reach it. The free list is shared, so a page
  // returned while an entry still names it can be handed to another processor and zeroed underneath
  // whoever is still translating through the stale entry it left behind. In the batched case that
  // means holding the addresses until the one invalidation at the end has run.
  std::vector<physaddr_t> pending;
  PageRelease released = {};

  for (auto va = start; va < end; va += kPageSize) {
    auto page = reinterpret_cast<void *>(va);
    auto pte = findUserPte(root, page);

    // Unmapping a range that was never mapped is not an error: the C library frees on paths where
    // it cannot know whether the mapping survived.
    if (!pte || (!pte->present() && !pte->protectedPage() && !pte->compressed())) {
      continue;
    }

    // A compressed page has no frame to give back and is not resident, so it is counted on its own
    // and its block goes here. There is nothing to shoot down: the entry the processor could have
    // cached was already invalid.
    if (pte->compressed()) {
      auto handle = pte->compressedHandle();
      pte->update(Pte(Pte::Type::kInvalid));
      ++released.compressed;
      released.compressedBytes += compressedBlockBytes(handle);
      releaseCompressedPage(handle);
      continue;
    }

    auto owned =
        (ownership == Ownership::kAll) || ((ownership == Ownership::kCopied) && pte->copied());
    released.owned += owned ? 1 : 0;

    auto physical = pte->physicalAddress();
    pte->update(Pte(Pte::Type::kInvalid));
    ++released.pages;

    // The tables above the leaf are left in place. They cost one page each and will be reused by
    // the next mapping in the same 2 MB, and destroyUserAddressSpace releases them either way.
    if (batched) {
      if (owned) {
        pending.push_back(physical);
      }
    } else {
      invalidateTlb(page);

      if (owned) {
        freePage(physical);
      }
    }
  }

  if (batched) {
    invalidateTlb();

    for (auto physical : pending) {
      freePage(physical);
    }
  }

  return released;
}

PageRelease freeUserPages(physaddr_t root, void *address, size_t size) {
  return releaseUserPages(root, address, size, Ownership::kAll);
}

// Takes one page out of an address space, but only if the entry there still names that frame.
//
// By frame rather than by address, because between a pageset giving a page up and this running a
// faulter can have put a different one at the same address -- and unmapping that one would be
// unmapping a page that is legitimately there. False means there was nothing of this frame's to
// take, which is the ordinary answer for a mapping that never touched the page.
//
// The frame is not freed. Whoever asked for this owns it and is the one that knows when nothing
// reaches it any more.
bool unmapUserPageIf(physaddr_t root, void *address, physaddr_t physical) {
  auto pte = findUserPte(root, address);
  if (!pte || (!pte->present() && !pte->protectedPage())) {
    return false;
  }

  // Said rather than left to fall out of physicalAddress(). A compressed entry has no frame, so it
  // cannot be the one the caller named, and reading one out of it would be reading a handle.
  if (pte->compressed()) {
    return false;
  }

  if (pte->physicalAddress() != physical) {
    return false;
  }

  pte->update(Pte(Pte::Type::kInvalid));
  invalidateTlb(address);
  return true;
}

bool protectUserPageIf(physaddr_t root, void *address, physaddr_t physical) {
  auto pte = findUserPte(root, address);

  // A compressed entry is not present, so it falls out here rather than at physicalAddress() --
  // which must not be asked of one. Said explicitly because "not present" reads as "nothing is
  // mapped here", and a compressed page is not nothing.
  if (!pte || pte->compressed() || !pte->present() || (pte->physicalAddress() != physical)) {
    return false;
  }

  // A copied page is this address space's own. Nothing outside is writing it back, so nothing
  // outside has any business making it read-only again.
  if (pte->copied() || !pte->writable()) {
    return false;
  }

  pte->update(Pte(*pte).readOnly());
  invalidateTlb(address);
  return true;
}

// The sweep's four operations on an entry. See kernel/include/kernel/compress.h for why none of
// them invalidates anything and why reattaching rebuilds rather than restoring a saved entry.
// The next address at or after `from` and below `limit` whose entry names something -- a page, a
// page held behind kNoAccess, or a compressed page -- or `limit` when there is none.
//
// A table that is not there is skipped whole rather than a page at a time, which is what makes a
// sweep of an address space cost a lookup per thing that is mapped instead of one per address it
// could have mapped. A process with a few megabytes of memory placed a hundred megabytes up is
// otherwise walked from the bottom every time and never reached.
uintptr_t nextUserPage(physaddr_t root, uintptr_t from, uintptr_t limit) {
  auto at = alignUp(from, kPageSize);

  while (at < limit) {
    auto address = reinterpret_cast<void *>(at);
    auto table = reinterpret_cast<Pte *>(physicalAddressToVirtual(root));
    auto missing = false;

    for (int level = 4; level > 1; --level) {
      auto entry = &table[tableIndex(address, level)];
      if (!entry->present()) {
        // Past everything this level's entry could have covered, which is 512 to the power of one
        // less than the level, in pages.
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

    // The leaf table, scanned from where the address falls rather than re-walked for each entry.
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

PageRelease freeCopiedUserPages(physaddr_t root, void *address, size_t size) {
  return releaseUserPages(root, address, size, Ownership::kCopied);
}

bool copyFromUserAddressSpace(physaddr_t root, void *destination, const void *address,
                              size_t size) {
  // Prove the whole range is there before copying any of it, so that a caller which gets false
  // never has to wonder how much of its buffer was touched.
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

    // Stop at the end of the destination page: consecutive user pages are not consecutive physical
    // ones, so a copy that ran past the boundary would land in the wrong place.
    auto chunk = std::min(size, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(address)));
    memcpy(physicalAddressToVirtual(physical), source, chunk);

    address = addPtr(address, chunk);
    source = addPtr(source, chunk);
    size -= chunk;
  }

  return true;
}

// Releases an address space: every user page, every table that led to one, and the level 4 table
// itself. Only the lower half is walked, since the upper half is the kernel's and is shared.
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
            // No frame to free -- that went back when the page was compressed. What this address
            // space still owns is the block, and nothing else names it.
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

// What the processor pushed about the fault. The two that are not asked about below are named
// because the printout decodes them: a caller reading the log should not have to know the bits.
static constexpr uint64_t kFaultPresent = 1; // a protection violation rather than a missing page
static constexpr uint64_t kFaultWrite = 2;
static constexpr uint64_t kFaultUser = 4;
static constexpr uint64_t kFaultReserved = 8; // a malformed entry, which is always this kernel's
static constexpr uint64_t kFaultFetch = 16;

// Whether the address space could have an answer to this. A missing page inside a reservation is
// not a failure -- it is where a page comes from -- and a write the entry refused is a
// copy-on-write page reaching the write it has been waiting for. Any other protection violation is
// an access the mapping does not allow however the page is produced, and a reserved bit fault is a
// malformed entry, which is this kernel's own bug.
static bool resolvable(uint64_t errorCode) {
  if (errorCode & kFaultReserved) {
    return false;
  }

  return !(errorCode & kFaultPresent) || (errorCode & kFaultWrite);
}

void pageFaultHandler(TrapFrame *frame) {
  // The faulting address has to come out of cr2 before anything else can fault and overwrite it.
  // Vector 14 is an interrupt gate for exactly this reason: a trap gate would leave interrupts on
  // through the register saves ahead of this, and a scheduler interrupt in that window would run
  // another thread, take its fault, and leave this one resolving somebody else's address.
  uintptr_t address;
  asm volatile("mov %%cr2, %0" : "=r"(address));

  // And no longer than that. Shooting down a translation busy-waits for every processor to
  // acknowledge an interrupt, so one sitting in here with interrupts off would hang whoever is
  // waiting on it.
  asm volatile("sti");

  auto *pointer = reinterpret_cast<void *>(address);

  if ((frame->cs & 3) && resolvable(frame->errorCode) && (address < kUserAddressLimit)) {
    // The exceptions stop here. Nothing catches on the way out of an exception handler, so one
    // leaving would unwind into a ring three rip with no unwind information and reach
    // std::terminate -- taking the system down over a process that ran out of memory.
    try {
      auto result = currentProcess()->addressSpace().fault(pointer, frame->errorCode & kFaultWrite,
                                                           frame->errorCode & kFaultFetch);
      if (result.resolved) {
        return;
      }
    } catch (const std::exception &e) {
      DbgPrintf("Page fault in process %u at %p could not be resolved: %s",
                currentProcess()->getId(), pointer, e.what());
    }
  }

  // A fault in ring three is the process's problem. Report it and destroy the process rather than
  // bringing the system down with it -- the process and not only the faulting thread, for the
  // reason terminateOrPanic gives: what a fault leaves unreasonable is shared.
  if (frame->cs & 3) {
    DbgPrintf("Page fault in process %u (%s) at %p (rip %p,%s%s%s%s%s)", currentProcess()->getId(),
              currentProcess()->getImageName().c_str(), pointer,
              reinterpret_cast<void *>(frame->rip),
              (frame->errorCode & kFaultPresent) ? " protection" : " not present",
              (frame->errorCode & kFaultWrite) ? " write" : " read",
              (frame->errorCode & kFaultUser) ? " user" : " supervisor",
              (frame->errorCode & kFaultReserved) ? " reserved" : "",
              (frame->errorCode & kFaultFetch) ? " fetch" : "");

    currentProcess()->exit(-1);
    terminateCurrentThread();
  }

  // In the panic message rather than a line ahead of it: consolePanicBegin clears the screen, so
  // anything reported here is gone on a machine whose only output is that screen.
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

void reservePte(void *address) {
  for (int i = 4; i >= 2; --i) {
    auto pte = getPte(address, i);
    if (pte->present()) {
      continue;
    }

    pte->update(
        Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute));
  }

  auto pte = getPte(address, 1);
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kReserved));
}

void switchPageTables(physaddr_t address) {
  asm volatile("mov %0, %%rax; mov %%rax, %%cr3" ::"r"(address) : "rax");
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

// One page, shot down on its own. Page zero is reserved as the invalid physical address, so the
// zero detachPage returns for a page that was reserved rather than mapped cannot be a page that was
// really there -- and a page that was not mapped has no translation to remove and nothing to give
// back.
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
