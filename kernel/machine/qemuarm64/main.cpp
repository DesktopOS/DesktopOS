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

// The memory map, out of the devicetree, in place of the PC's multiboot tags. The portable page
// database wants two numbers and then a list of what is free: the highest address that exists, and
// the top of the range the database itself is placed in.
//
// The database is an entry per page from physical zero, so on a board whose RAM starts a gigabyte
// up -- as this one's does -- the entries below it describe memory that is not there. They stay
// reserved, which is what they would be anyway.
void parseMemoryMap() {
  MemoryRange banks[8];
  auto count = devicetreeMemory(Devicetree, banks, countof(banks));
  if (!count) {
    panic("The devicetree describes no memory");
  }

  if (count > countof(banks)) {
    panic("The devicetree describes more memory banks than this kernel expects");
  }

  physaddr_t highestAvailable = 0;
  for (size_t i = 0; i < count; ++i) {
    DbgPrintf("Memory bank %p-%p (%llu MB)", banks[i].start, banks[i].start + banks[i].size,
              banks[i].size / 0x100000);
    highestAvailable = std::max(highestAvailable, banks[i].start + banks[i].size);
  }

  // The database goes at the top of the highest bank, which on a single-bank board is the top of
  // memory. The PC picks the range starting at 1 MB instead, because that is the one its firmware
  // guarantees is contiguous; here the devicetree says what is contiguous, so there is nothing to
  // guess.
  initializePageDatabase(highestAvailable, highestAvailable);

  for (size_t i = 0; i < count; ++i) {
    markPageRangeFree(banks[i].start, banks[i].size);
  }

  // Everything the firmware asked to keep. Done after the banks are free rather than before,
  // because marking a page in use is only allowed once it exists and is free.
  MemoryRange reserved[8];
  auto reservations = devicetreeReservations(Devicetree, reserved, countof(reserved));
  if (reservations > countof(reserved)) {
    panic("The devicetree reserves more ranges than this kernel expects");
  }

  for (size_t i = 0; i < reservations; ++i) {
    DbgPrintf("Firmware reservation %p-%p", reserved[i].start,
              reserved[i].start + reserved[i].size);
    markPageRangeInUse(reserved[i].start, reserved[i].size);
  }
}

// The kernel's own image, from the program headers rather than from the linker symbols: the two
// agree, but the headers are what the memory manager maps from a few steps later, and taking both
// from one source is what keeps them agreeing.
static void markKernelPages() {
  for (ElfW(Half) i = 0; i < KernelExecutable.ehdr()->e_phnum; ++i) {
    auto phdr = KernelExecutable.phdr(i);
    if (phdr->p_type == PT_LOAD) {
      if (phdr->p_paddr % kPageSize) {
        panic("The Desktop kernel is corrupt");
      }

      markPageRangeInUse(phdr->p_paddr, phdr->p_memsz);
    }
  }
}

// The devicetree itself, which QEMU leaves in RAM below the kernel. Nothing has copied it out, and
// the memory map was just read from it, so it has to stop being free before anything can allocate.
static void markDevicetreePages() {
  auto physical = virtualAddressToPhysical(Devicetree);
  markPageRangeInUse(physical, __builtin_bswap32(Devicetree->totalSize));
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

  parseMemoryMap();
  markKernelPages();
  markDevicetreePages();

  // The port stops here. initializeMemory() is next: it builds the free page list, gives the kernel
  // an address space of its own with per-segment permissions taken from the program headers, and
  // starts using it -- all of which needs the paging in kernel/arch/aarch64/paging.cpp, which is
  // still a set of stubs.
  DbgPrintf("Paging is not implemented yet; halting.");
  haltForever();
}
} // namespace desktop::kernel::boot
