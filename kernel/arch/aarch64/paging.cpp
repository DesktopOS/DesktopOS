/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/pte.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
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

void freePte(void *address) { panic("Paging is not implemented on aarch64"); }

void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache) {
  panic("Paging is not implemented on aarch64");
}

void reservePte(void *address) { panic("Paging is not implemented on aarch64"); }

void unmapPage(void *address, bool free) { panic("Paging is not implemented on aarch64"); }
} // namespace desktop::kernel
