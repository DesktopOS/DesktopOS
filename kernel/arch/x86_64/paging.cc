/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

//
// constinit for the same reason as the boot tables in memory/init.cc: these
// are filled by boot.asm before any C++ runs, so they must reach .bss by static
// initialization. A dynamic initializer would run afterwards and wipe them.
//
constinit Pte Hyperspace1[512] Aligned(kPageSize) = {};
constinit Pte Hyperspace2[512] Aligned(kPageSize) = {};
constinit Pte Hyperspace3[512] Aligned(kPageSize) = {};
constinit Pte KernelPageDirectory[512] Aligned(kPageSize) = {};
static constexpr int kTlbFlushThreshold = 33;

static void invalidateTlbAddressIpiWorker(void *address) {
  asm volatile("invlpg (%0)" ::"r"(address));
}

static void invalidateTlbGlobalIpiWorker(void *context) {
  asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
               "%%rax, %%cr4" ::
                   : "rax");

  //
  // Now that the entire TLB has been flushed, any page currently free in the hyperspace bitmap is
  // also flushed.
  //
  currentPcb()->HyperspaceFlushed.store(currentPcb()->HyperspaceFree);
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
  //
  // Reload cr3 on the current processor. This does not invalidate global pages, but does
  // invalidate hyperspace pages (which are not global).
  //
  asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
  currentPcb()->HyperspaceFlushed.store(currentPcb()->HyperspaceFree);
}

void invalidateTlb(void *address, void *process) {
  if (processorCount() == 0) {
    asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov "
                 "%%rax, %%cr4" ::
                     : "rax");
    return;
  }

  if (process) {
    asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
    assert(false);
  } else if (address) {
    ipiCall(invalidateTlbAddressIpiWorker, address);
  } else {
    ipiCall(invalidateTlbGlobalIpiWorker);
  }
}

void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache) {
  auto pte = getPte(address, 1);
  assert(pte->reserved());

  pte->update(Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true));
}

void pageFaultHandler(TrapFrame *frame) { panic("Page fault", frame); }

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

    pte->update(Pte(Pte::Type::kPhysical, allocatePage(true), MemoryPermissions::kReadWriteExecute)
                    .global(true));
  }

  auto pte = getPte(address, 1);
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::kReserved));
}

void switchPageTables(physaddr_t address) {
  asm volatile("mov %0, %%rax; mov %%rax, %%cr3" ::"r"(address) : "rax");
}

void unmapPage(void *address, bool shouldFreePage) {
  auto pte = getPte(address, 1);
  assert(pte->present() || pte->reserved());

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
} // namespace desktop::kernel
