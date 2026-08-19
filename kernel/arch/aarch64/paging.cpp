/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <arch/pte.h>
#include <kernel/boot.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/processor.h>

// The address space the kernel boots into is the two block descriptors start.S installs, which is
// enough to run out of and not enough to do anything else with. Everything below is what turns that
// into a real address space -- per-page permissions from the kernel's own program headers, the
// direct map, a pool to map devices into, and faulting user pages in on demand -- and none of it is
// written yet.
//
// The shape to reproduce is kernel/arch/x86_64/paging.cpp. Two things genuinely differ and are
// worth knowing before starting:
//
//   There is no recursive self map. TTBR1 gives the kernel a translation root of its own, so a walk
//   goes through the direct map -- which is what findUserPte already does on both ports -- and
//   createUserAddressSpace allocates an empty root rather than copying the kernel's half into it.
//
//   TLB maintenance is explicit and it is broadcast. Every page table write needs a
//   `dsb ishst; tlbi ...is; dsb ish; isb` around it, which x86-64 never had to express because
//   invlpg is implicit enough; in exchange the inner-shareable TLBI reaches every processor in
//   hardware, so the shootdown IPI and its batching threshold have no counterpart here.

namespace desktop::kernel {

// A page table entry is published with a store and a barrier, and the caller invalidates whatever
// the old value might still be cached as. The store is through a volatile reference so the compiler
// cannot split, reorder or elide it, and dsb ishst is what makes it visible to the table walkers of
// every processor in the inner shareable domain before anything after it happens.
//
// The imported DesktopRPI code had a seq_cst fence here and no TLB maintenance anywhere at all,
// which on this architecture is a correctness bug rather than a missed optimisation: nothing
// invalidates a stale translation by itself.
void Pte::update(Pte pte) {
  *const_cast<volatile uint64_t *>(&mAsInt) = pte.mAsInt;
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
physaddr_t KernelRootPhysical;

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

void unmapPage(void *address, bool shouldFreePage) {
  auto pte = getPte(address, 1);
  assert(pte && (pte->present() || pte->reserved()));

  if (!pte->present()) {
    shouldFreePage = false;
  }

  auto physical = pte->physicalAddress();
  pte->update(Pte(Pte::Type::kReserved));

  invalidateTlb(address);

  if (shouldFreePage) {
    freePage(physical);
  }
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
          if (level3[index3].present()) {
            freePage(level3[index3].physicalAddress());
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

// Takes this processor off an address space that is about to be destroyed. There is one processor,
// so there is nobody to ask: the x86-64 counterpart sends an inter-processor interrupt because
// another processor may still be standing on the root.
void abandonAddressSpace(physaddr_t root, physaddr_t replacement) {
  if (currentPageDirectory() != root) {
    return;
  }

  switchPageTables(replacement);
  currentPcb()->pageDirectory = replacement;
  currentPcb()->currentProcess = Process::system();
  invalidateLocalTlb();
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
