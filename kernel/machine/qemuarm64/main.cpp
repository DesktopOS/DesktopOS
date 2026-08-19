/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"

char **__environ;

namespace desktop::kernel::boot {

// Physical address of the flattened devicetree, as start.S received it in x0. Everything this
// machine knows about itself beyond the two addresses hard-wired into the boot page tables has to
// come out of here: how much memory there is, where the interrupt controller lives, what the timer
// is wired to. Nothing reads it yet.
static const FdtHeader *Devicetree;

// The identity map exists only to carry the instruction stream across enabling the MMU, and start.S
// is long past that by the time anything here runs. Leaving TTBR0 loaded would leave the low half
// of every address a writable, executable alias of physical memory, which is the difference between
// a null dereference that faults and one that succeeds.
static void releaseIdentityMap() {
  asm volatile("msr ttbr0_el1, xzr\n"
               "dsb ish\n"
               "tlbi vmalle1\n"
               "dsb ish\n"
               "isb" ::
                   : "memory");
}

void startup(uintptr_t devicetree) {
  initializeExceptionHandling();
  initializeDebugging();
  releaseIdentityMap();

  DbgPrintf("Desktop Operating System");
  DbgPrintf("Copyright (C) Andrew Harper");

  Devicetree = findDevicetree(devicetree);
  if (!Devicetree) {
    panic("The boot loader did not supply a devicetree");
  }

  // The port stops here. What comes next, in this order, is the memory map out of the devicetree,
  // the page database, and the kernel's own address space -- and only then _init, which runs the
  // static constructors.
  //
  // That last one is worth knowing about before starting: the constructors allocate, so they need
  // a heap, which needs paging. The PC runs _init from startup.S before any of this and gets away
  // with it only because its boot page tables are built in assembly, so reservePte works from the
  // first instruction. Here the equivalent tables map two gigabytes with block descriptors and
  // nothing finer, which is enough to run out of and not enough to allocate from.
  DbgPrintf("Memory management is not implemented yet; halting.");
  haltForever();
}
} // namespace desktop::kernel::boot
