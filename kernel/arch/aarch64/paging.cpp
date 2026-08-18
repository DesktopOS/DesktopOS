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

void freePte(void *address) { panic("Paging is not implemented on aarch64"); }

void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache) {
  panic("Paging is not implemented on aarch64");
}

void reservePte(void *address) { panic("Paging is not implemented on aarch64"); }

void unmapPage(void *address, bool free) { panic("Paging is not implemented on aarch64"); }
} // namespace desktop::kernel
