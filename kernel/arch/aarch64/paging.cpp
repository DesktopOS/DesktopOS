/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/boot.h>
#include <arch/pte.h>
#include <cstring>
#include <kernel/boot.h>
#include <kernel/compress.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

// The counterpart of kernel/arch/x86_64/paging.cpp: the kernel's own tables, built once during
// boot, and the user tables a process is made of. Three things genuinely differ from that port and
// are worth knowing before reading:
//
//   There is no recursive self map. TTBR1 gives the kernel a translation root of its own, so a walk
//   goes through the direct map -- which is what findUserPte does on both ports -- and
//   createUserAddressSpace allocates an empty root rather than copying the kernel's half into it.
//
//   TLB maintenance is explicit and it is broadcast. Every page table write needs a
//   `dsb ishst; tlbi ...is; dsb ish; isb` around it, which x86-64 never had to express because
//   invlpg is implicit enough; in exchange the inner-shareable TLBI reaches every processor in
//   hardware, so the shootdown IPI has no counterpart here. Batching a range still pays, because
//   the barriers are what a page at a time was spending, and so does the threshold past which
//   flushing everything beats naming addresses one by one.
//
//   Replacing a live translation is break-before-make. Writing one valid entry over another that
//   names a different page is architecturally a misprogrammed translation, whatever the
//   invalidation afterwards says, so remapCopiedUserPage takes the old entry down and shoots it
//   down before it puts the new one up. x86-64 can simply overwrite.

namespace desktop::kernel {

// Where invalidateTlbRange stops naming addresses and flushes everything instead. The same number
// the x86-64 port uses, for the same reason: past it, the work of walking the list overtakes what
// keeping the other translations is worth.
static constexpr size_t kTlbFlushThreshold = 33;

namespace boot {
// The kernel's own translation root, once archPrepareKernelAddressSpace has built it. Out here
// rather than beside KernelRoot below because a processor being started is given it.
physaddr_t KernelRootPhysical;
} // namespace boot

// A page table entry is published with a store and a barrier, and the caller invalidates whatever
// the old value might still be cached as. The store is through a volatile reference so the compiler
// cannot split, reorder or elide it, and dsb ishst is what makes it visible to the table walkers of
// every processor in the inner shareable domain before anything after it happens.
//
// A new kernel mapping needs an isb as well, and it is not optional. A processor may walk a table
// speculatively, and a walk that ended in a translation fault can still be sitting in the pipeline
// when the entry that would have satisfied it is written: without a context synchronization event
// the instruction that started that walk takes the fault it already resolved, against an entry that
// is by then valid. It shows as a page fault on a kernel address whose descriptor reads valid from
// the fault handler -- a thread's kernel stack, one instruction after the page was mapped. Nothing
// forces the event on this path otherwise, where a user mapping has the return to EL0 to do it.
//
// The imported DesktopRPI code had a seq_cst fence here and no TLB maintenance anywhere at all,
// which on this architecture is a correctness bug rather than a missed optimisation: nothing
// invalidates a stale translation by itself.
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

// Broadcast, in hardware. The inner shareable variants of TLBI reach every processor in the domain,
// so there is no counterpart here to the x86-64 shootdown IPI or to the threshold that decides when
// a range is large enough to be worth flushing wholesale instead.
//
// vaae1is rather than vae1is: "all ASID" invalidates the address in every address space, which is
// what a kernel mapping -- global, and so tagged with no ASID -- needs.
void invalidateTlb(void *address) {
  if (address) {
    asm volatile("dsb ishst\n"
                 "tlbi vaae1is, %0\n"
                 "dsb ish\n"
                 "isb" ::"r"(reinterpret_cast<uintptr_t>(address) >> 12)
                 : "memory");
    return;
  }

  asm volatile("dsb ishst\n"
               "tlbi vmalle1is\n"
               "dsb ish\n"
               "isb" ::
                   : "memory");
}

// A run of addresses. There is no interprocessor interrupt to save here -- the invalidation is
// broadcast by the instruction itself -- but the barriers around it are per call rather than per
// address, and those are what a page at a time was paying for.
//
// The threshold is the same one the x86-64 port uses to decide a range is not worth naming
// address by address.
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
        "tlbi vaae1is, %0" ::"r"((reinterpret_cast<uintptr_t>(address) + i * kPageSize) >> 12));
  }

  asm volatile("dsb ish\n"
               "isb" ::
                   : "memory");
}

// The same instruction sequence, over addresses that need not be consecutive. What both of these
// save is the barriers rather than the invalidations: a tlbi is one instruction the hardware
// broadcasts, where the dsb on either side of it waits for every processor in the domain to answer.
//
// No threshold here. A caller with a list has already decided which addresses are worth naming --
// it built the list -- so flushing everything instead would throw away translations it deliberately
// did not ask about.
void invalidateTlbPages(const uintptr_t *pages, size_t count) {
  if (!count) {
    return;
  }

  asm volatile("dsb ishst" ::: "memory");

  for (size_t i = 0; i < count; ++i) {
    asm volatile("tlbi vaae1is, %0" ::"r"(pages[i] >> 12));
  }

  asm volatile("dsb ish\n"
               "isb" ::
                   : "memory");
}

// The same, for this processor alone. There is no cheaper instruction than the broadcast one on
// this architecture -- the non-shareable variants are not faster, they are just less correct -- so
// this exists to satisfy the interface rather than to save anything.
void invalidateLocalTlb() {
  asm volatile("dsb nshst\n"
               "tlbi vmalle1\n"
               "dsb nsh\n"
               "isb" ::
                   : "memory");
}

namespace {
// Levels are numbered as the x86-64 port numbers them -- 1 is the leaf and 4 is the root -- because
// kernel/memory/ names them and reads the same on both. ARM counts the other way, 0 at the root, so
// portable level L is ARM level 4 - L and the address bits it selects start at 12 + 9 * (L - 1).
constexpr unsigned indexAt(uintptr_t address, int level) {
  return (address >> (12 + 9 * (level - 1))) & 0x1ff;
}

// Anything in the high half is translated through TTBR1, which is the kernel's own root and is
// written once. Everything else is a process's, through TTBR0.
bool isKernelAddress(const void *address) { return reinterpret_cast<intptr_t>(address) < 0; }

// The table an entry points at, through the direct map. There is no recursive self map here: TTBR1
// means the kernel's tables are not in every address space's root, so there is nothing for a self
// map to be recursive about, and the direct map reaches any table by physical address.
Pte *tableBelow(const Pte *entry) {
  return static_cast<Pte *>(physicalAddressToVirtual(entry->physicalAddress()));
}

// The kernel's root table, which changes exactly once: boot builds a finished one beside the block
// descriptors start.S came up on, and everything reserved or mapped between those two moments goes
// into the new one while the processor is still running out of the old.
//
// This is what the x86-64 port does by repointing its self map, and for the same reason -- the
// kernel image cannot be remapped a page at a time underneath the instruction stream doing the
// remapping.
Pte *KernelRoot = KernelPageDirectory;

Pte *rootTable(const void *address) {
  if (isKernelAddress(address)) {
    return KernelRoot;
  }

  return static_cast<Pte *>(physicalAddressToVirtual(currentPageDirectory()));
}
} // namespace

// Walks to the entry at `level`, or returns null if nothing on the way there exists. Unlike the
// x86-64 counterpart -- which computes an address in the self map and so always has something to
// point at -- this has to walk, so a caller that means to create the path says so by calling
// reservePte instead.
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

// Creates the path down to `address` and marks the leaf reserved, which is what says an address is
// spoken for before anything is mapped there.
//
// The intermediate entries are built with the ordinary constructor even though a table descriptor
// reads almost none of what it sets: for a table, everything in bits 11:2 -- the attribute index,
// the access permissions, shareability, the access flag -- is ignored by the hardware, and the
// execute-never bits it does define live at 59 and 60 rather than at 53 and 54. So what this writes
// is either the address, the two bits that make it a table, or ignored. Access is restricted at the
// leaf, not on the way down.
void reservePte(void *address) {
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto kernel = isKernelAddress(address);
  auto table = rootTable(address);

  for (int level = 4; level > 1; --level) {
    auto entry = &table[indexAt(addr, level)];

    if (!entry->present()) {
      auto next =
          Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute);
      entry->update(kernel ? next.global(true) : next.user(true));
    } else if (!entry->table()) {
      // A block descriptor where a table was wanted. Splitting one while the processor is running
      // out of it is exactly what break-before-make forbids, so boot builds the finished tables
      // separately instead -- see archPrepareKernelAddressSpace below.
      panic("Page table entry is a block");
    }

    table = tableBelow(entry);
  }

  auto pte = &table[indexAt(addr, 1)];
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kReserved));
}

void freePte(void *address) {
  auto pte = getPte(address, 1);
  assert(pte && pte->reserved());

  pte->update(Pte(Pte::Type::kInvalid));
}

// No TLB maintenance, and that is architectural rather than an omission: a translation table walk
// may not cache an invalid entry, so nothing can be holding a stale translation for an address that
// was reserved a moment ago. Going the other way does need it, which is why unmapPage invalidates
// and this does not.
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

// The translation root of a process, which starts empty.
//
// Nothing of the kernel's is copied into it. The kernel translates through TTBR1, so this root
// describes the low half and nothing else -- where the x86-64 counterpart has to share its upper
// half with every other address space and then repoint the self map inside it, because there the
// two halves are one set of tables.
physaddr_t createUserAddressSpace() { return allocatePage(true); }

// Walks `root` to the leaf covering `address`, or returns null if nothing on the way there exists.
// The walk goes through the direct map, which is how every walk on this port is done.
Pte *findUserPte(physaddr_t root, void *address) {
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

physaddr_t userPhysicalAddress(physaddr_t root, void *address) {
  auto pte = findUserPte(root, pageAlign(address));
  if (!pte || !pte->present()) {
    return 0;
  }

  return pte->physicalAddress() + pageOffset(reinterpret_cast<uintptr_t>(address));
}

// Walks down to the leaf, creating any table that does not exist yet.
//
// The intermediate entries are marked as reaching user memory even though ARM does not require it:
// a table descriptor's permission bits are restrictive only, so one left permissive grants nothing
// by itself and the leaf is what actually decides. Setting it anyway is what makes this walk and
// the x86-64 one -- where the bit is demanded at every level -- read the same.
PageTableChange mapUserPage(physaddr_t root, void *address, physaddr_t physical,
                            MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) < kUserAddressLimit);
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  uint64_t tables = 0;
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto table = static_cast<Pte *>(physicalAddressToVirtual(root));

  for (int level = 4; level > 1; --level) {
    auto entry = &table[indexAt(addr, level)];

    if (!entry->present()) {
      entry->update(
          Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute)
              .user(true));
      ++tables;
    }

    assert(entry->table() && entry->user());
    table = tableBelow(entry);
  }

  auto pte = &table[indexAt(addr, 1)];

  // Not merely "not present". A protected page and a compressed one are both invalid to the
  // hardware and both name something the kernel still owns, so mapping over either would lose it
  // silently -- which is exactly the mistake this assert exists to catch.
  assert(pte->invalid());

  // No TLB maintenance, and that is architectural rather than an omission: a translation table walk
  // may not cache an invalid entry, so nothing can be holding a stale translation for an address
  // that had none a moment ago.
  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true));
  return {1, tables};
}

// Points an entry that is already there at a different page. mapUserPage refuses to write over a
// live entry, which is what catches a mapping made twice; this is the one case where replacing one
// is the point, and it is where a copy-on-write page arrives.
//
// Break-before-make, because the entry being replaced names a different page. Writing one valid
// entry straight over another is architecturally a misprogrammed translation -- a processor is
// entitled to have both cached and to use either -- so the old one goes down and is shot down
// before the new one goes up.
void remapCopiedUserPage(physaddr_t root, void *address, physaddr_t physical,
                         MemoryPermissions permissions, MemoryCache cache) {
  assert(reinterpret_cast<uintptr_t>(address) % kPageSize == 0);

  auto pte = findUserPte(root, address);
  assert(pte && pte->present());

  pte->update(Pte(Pte::Type::kInvalid));
  invalidateTlb(address);

  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).user(true).copied(true));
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

void protectUserPages(physaddr_t root, void *address, size_t size, MemoryPermissions permissions,
                      MemoryCache cache, bool copyOnWrite) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  bool invalidated = false;

  // Break every live entry before making its replacement. Protected entries are already invalid
  // in hardware and were shot down when they became protected, so they need no first step.
  //
  // A compressed page is skipped by both passes, and that is the answer rather than an omission: it
  // stays compressed while the record refuses access and comes back the first time the addresses
  // are touched after the protection is lifted. There is no entry to rewrite in between.
  for (auto va = start; va < end; va += kPageSize) {
    auto pte = findUserPte(root, reinterpret_cast<void *>(va));
    if (!pte || !pte->present()) {
      continue;
    }

    auto replacement = Pte(Pte::Type::kProtected, pte->physicalAddress()).copied(pte->copied());
    pte->update(replacement);
    invalidated = true;
  }

  if (invalidated) {
    invalidateTlbRange(reinterpret_cast<void *>(start), (end - start) / kPageSize);
  }

  if (permissions == MemoryPermissions::kNoAccess) {
    return;
  }

  // Invalid-to-valid needs no further maintenance: an invalid translation may not be retained by
  // a table walk, and any entry that was live above was invalidated before reaching this pass.
  for (auto va = start; va < end; va += kPageSize) {
    auto pte = findUserPte(root, reinterpret_cast<void *>(va));
    if (!pte || !pte->protectedPage()) {
      continue;
    }

    auto copied = pte->copied();
    auto applied = effectivePermissions(permissions, copyOnWrite, copied);
    pte->update(Pte(Pte::Type::kPhysical, pte->physicalAddress(), applied, cache)
                    .user(true)
                    .copied(copied));
  }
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

namespace {
// Which of the pages behind a range this address space owns and has to give back.
enum class Ownership {
  kNone,   // every one of them belongs to a pageset
  kAll,    // every one of them was produced here
  kCopied, // both, and the entry's copied bit says which
};

// How many pages one pass takes down before it invalidates them and gives them back.
//
// What this bounds is the barriers. Invalidating a page on its own costs `dsb ishst; tlbi; dsb ish;
// isb`, and three of those four wait for every processor in the inner shareable domain, so a page
// at a time was four barriers per page. The comment here used to say a batch had nothing to save
// because the hardware broadcasts the invalidation; that is true of the tlbi and false of the dsb
// around it, and it was only ever true in the sense that an emulator charges nothing for either.
// Measured on a real processor, this function costs about 112 ms of a test run at one page per
// pass and about 52 ms at thirty-two -- roughly 0.6 microseconds a page, which is what the barriers
// were.
//
// Thirty-two rather than more because what is left after it is no longer the barriers. It is not
// what makes ending a process slow either: that is a second of work of which this is fifty
// milliseconds.
//
// A fixed array rather than a list of the whole range, which is what the x86-64 counterpart keeps.
// The path that ends the largest process is taken *because* the machine is out of memory, and it
// must not need any to run.
//
// Batched by pages taken down rather than by addresses looked at, so that unmapping a mostly empty
// reservation still costs one invalidation per page that was really there rather than one per page
// of address space.
constexpr size_t kReleaseBatch = 32;

// Takes the entries down, and gives the pages back only if this address space is what owns them.
// The three callers below are the same walk and differ in that one question, which is asked beside
// the entry that decides it -- once per page, because a copy-on-write range is the case where two
// pages of one range can answer it differently.
PageRelease releaseUserPages(physaddr_t root, void *address, size_t size, Ownership ownership) {
  auto start = reinterpret_cast<uintptr_t>(pageAlign(address));
  auto end = alignUp(reinterpret_cast<uintptr_t>(address) + size, kPageSize);
  PageRelease released = {};

  // What this pass has taken down and not yet invalidated, and the frames of those it owes back.
  // Two arrays rather than one of pairs because they do not fill at the same rate: a copy-on-write
  // range takes down pages it does not own.
  uintptr_t taken[kReleaseBatch];
  physaddr_t owing[kReleaseBatch];
  size_t takenCount = 0;
  size_t owingCount = 0;

  // A page goes back only once nothing can still reach it. The free list is shared, so a page
  // returned while an entry still names it can be handed to another processor and zeroed underneath
  // whoever is still translating through the stale entry it left behind -- which is why the
  // invalidation is before the frees and not beside them.
  auto retire = [&]() {
    invalidateTlbPages(taken, takenCount);

    for (size_t i = 0; i < owingCount; ++i) {
      freePage(owing[i]);
    }

    takenCount = 0;
    owingCount = 0;
  };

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

    // The tables above the leaf are left in place. They cost one page each and will be reused by
    // the next mapping in the same two megabytes, and destroyUserAddressSpace releases them either
    // way.
    pte->update(Pte(Pte::Type::kInvalid));
    ++released.pages;

    taken[takenCount++] = va;
    if (owned) {
      owing[owingCount++] = physical;
    }

    if (takenCount == kReleaseBatch) {
      retire();
    }
  }

  retire();
  return released;
}
} // namespace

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

  // Break before make, as every replacement of a live entry here does. Taking permissions away
  // without it is architecturally permitted, but a window where the entry is invalid costs one
  // resolvable fault at worst and keeps this the same shape as everything around it.
  auto replacement = Pte(*pte).readOnly();
  pte->update(Pte(Pte::Type::kInvalid));
  invalidateTlb(address);

  pte->update(replacement);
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
    auto table = static_cast<Pte *>(physicalAddressToVirtual(root));
    auto missing = false;

    for (int level = 4; level > 1; --level) {
      auto entry = &table[indexAt(at, level)];
      if (!entry->table()) {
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

    // Stop at the end of the source page: consecutive user pages are not consecutive physical ones,
    // so a copy that ran past the boundary would read the wrong memory.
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

    auto chunk = std::min(size, kPageSize - pageOffset(reinterpret_cast<uintptr_t>(address)));
    memcpy(physicalAddressToVirtual(physical), source, chunk);

    address = addPtr(address, chunk);
    source = addPtr(source, chunk);
    size -= chunk;
  }

  return true;
}

// Frees every table a user address space is made of, and the pages under them. The kernel's half is
// not walked because it is not here: TTBR1 is a root of its own, so this root describes the process
// and nothing else -- where the x86-64 counterpart has to stop at level 4 entry 256 to avoid
// freeing the kernel out from under every other process.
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
            // No frame to free -- that went back when the page was compressed. What this address
            // space still owns is the block, and nothing else names it.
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
  physaddr_t root;
  physaddr_t replacement;
};

void abandonAddressSpaceWorker(void *context) {
  auto request = static_cast<const AbandonRequest *>(context);

  // The register rather than the cached copy in the control block. A processor that has not yet run
  // the scheduler has never written the cached one, and startProcessors leaves the two disagreeing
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
  invalidateLocalTlb();
}
} // namespace

// Gets every processor off an address space that is about to be destroyed. Not just this one: a
// thread of the dying process was last running somewhere, and nothing moves that processor's TTBR0
// until it switches threads -- so a processor left standing on these tables translates through
// pages that have gone back to the free list and are zeroed by the next allocation.
void abandonAddressSpace(physaddr_t root, physaddr_t replacement) {
  AbandonRequest request{root, replacement};
  ipiCall(abandonAddressSpaceWorker, &request);
}

// TTBR0, which is the process half. TTBR1 is the kernel's and is written once, by
// archActivateKernelAddressSpace, and never again -- so unlike the x86-64 CR3 reload this switches
// a process without disturbing anything of the kernel's, and there are no global pages to preserve
// across it because the kernel's mappings are not in this root at all.
void switchPageTables(physaddr_t address) {
  asm volatile("msr ttbr0_el1, %0\n"
               "isb" ::"r"(address)
               : "memory");
}

// Only TTBR0 changes, and there are no global pages to preserve across it: unlike the x86-64 CR3
// reload, which swaps the kernel's mappings out and back in with the process's, the kernel lives in
// TTBR1 and is not part of what is being switched.
void switchAddressSpace(physaddr_t pageDirectory) {
  if (currentPageDirectory() == pageDirectory) {
    return;
  }

  switchPageTables(pageDirectory);
  invalidateLocalTlb();
}

physaddr_t kernelPageDirectory() { return boot::KernelRootPhysical; }

physaddr_t currentPageDirectory() {
  physaddr_t address;
  asm volatile("mrs %0, ttbr0_el1" : "=r"(address));
  return address;
}

namespace boot {
// Nothing to reserve. The virt board holds its secondary cores powered off until the kernel issues
// a PSCI CPU_ON, so there is no trampoline placed anywhere for one to start on.
void archReserveBootPages() {}

// Builds the address space the kernel runs in from here on, beside the one it is running in now.
//
// start.S came up on two block descriptors: a gigabyte of Device memory at kernel_mapping_addr and
// a gigabyte of normal memory covering the image. The image has to be remapped a page at a time so
// that each program header gets its own permissions, and a block cannot be split into a table while
// the processor is executing out of it -- break-before-make means invalidating it first, and what
// would be invalidated is the instruction stream doing the invalidating.
//
// So a second root is built here instead, and everything reserved or mapped from now on goes into
// it. The direct map carries over wholesale, the Device gigabyte carries over as the block it
// already is, and the kernel's own gigabyte is left empty for the program headers to fill.
void archPrepareKernelAddressSpace() {
  KernelRootPhysical = allocatePage(true);
  auto root = static_cast<Pte *>(physicalAddressToVirtual(KernelRootPhysical));

  root[indexAt(kDirectMapBase, 4)] = KernelPageDirectory[indexAt(kDirectMapBase, 4)];

  auto levelOnePhysical = allocatePage(true);
  auto levelOne = static_cast<Pte *>(physicalAddressToVirtual(levelOnePhysical));
  levelOne[indexAt(kKernelMappingBase, 3)] = KernelL1[indexAt(kKernelMappingBase, 3)];

  root[indexAt(kKernelMappingBase, 4)] =
      Pte(Pte::Type::kPhysical, levelOnePhysical, MemoryPermissions::kReadWriteExecute)
          .global(true);

  KernelRoot = root;
}

// One register write. The new root maps this instruction stream at the address it is already
// running at, which is what makes replacing a translation base register underneath it legal.
void archActivateKernelAddressSpace() {
  asm volatile("msr ttbr1_el1, %0\n"
               "isb" ::"r"(KernelRootPhysical)
               : "memory");

  invalidateTlb();
}
} // namespace boot
} // namespace desktop::kernel
