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
// constinit for the same reason as the boot tables in memory/init.cpp: these
// are filled by boot.asm before any C++ runs, so they must reach .bss by static
// initialization. A dynamic initializer would run afterwards and wipe them.
//
constinit Pte Hyperspace1[512] Aligned(PageSize) = {};
constinit Pte Hyperspace2[512] Aligned(PageSize) = {};
constinit Pte Hyperspace3[512] Aligned(PageSize) = {};
constinit Pte KernelPageDirectory[512] Aligned(PageSize) = {};
static constexpr int TlbFlushThreshold = 33;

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

  pte->update(Pte(Pte::Type::Invalid));
}

Pte *getPte(void *address, int level) {
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  constexpr uintptr_t offset1 = 0xffff800000000000;
  constexpr uintptr_t offset2 = offset1 + 0x4000000000;
  constexpr uintptr_t offset3 = offset2 + 0x20000000;
  constexpr uintptr_t offset4 = offset3 + 0x100000;
  constexpr uintptr_t mask4 = 0xff8;
  constexpr uintptr_t mask3 = mask4 + 0x1ff000;
  constexpr uintptr_t mask2 = mask3 + 0x3fe00000;
  constexpr uintptr_t mask1 = mask2 + 0x7fc0000000;

  switch (level) {
  case 4:
    return reinterpret_cast<Pte *>(offset4 + ((addr >> 36) & mask4));

  case 3:
    return reinterpret_cast<Pte *>(offset3 + ((addr >> 27) & mask3));

  case 2:
    return reinterpret_cast<Pte *>(offset2 + ((addr >> 18) & mask2));

  case 1:
    return reinterpret_cast<Pte *>(offset1 + ((addr >> 9) & mask1));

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

  pte->update(Pte(Pte::Type::Physical, physical, permissions, cache).global(true));
}

void pageFaultHandler(TrapFrame *frame) { panic("Page fault", frame); }

void protectPages(void *start, size_t size, MemoryPermissions permissions) {
  auto pages = pagesInSpan(start, size);

  for (size_t i = 0; i < pages; ++i) {
    auto pte = getPte(addPtr(start, i * PageSize), 1);
    assert(pte->present());

    Pte temp = *pte;
    temp.permissions(permissions);
    pte->update(temp);

    if (pages <= TlbFlushThreshold) {
      invalidateTlb(addPtr(start, i * PageSize));
    }
  }

  if (pages > TlbFlushThreshold) {
    invalidateTlb();
  }
}

void reservePte(void *address) {
  for (int i = 4; i >= 2; --i) {
    auto pte = getPte(address, i);
    if (pte->present()) {
      continue;
    }

    pte->update(Pte(Pte::Type::Physical, allocatePage(true), MemoryPermissions::ReadWriteExecute)
                    .global(true));
  }

  auto pte = getPte(address, 1);
  assert(pte->invalid());
  pte->update(Pte(Pte::Type::Reserved));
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
  pte->update(Pte(Pte::Type::Reserved));

  invalidateTlb(address);

  if (shouldFreePage) {
    freePage(physical);
  }
}
} // namespace desktop::kernel
