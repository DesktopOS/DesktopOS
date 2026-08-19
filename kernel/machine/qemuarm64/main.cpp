/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <arch/gic.h>
#include <arch/pte.h>
#include <arch/time.h>

char **__environ;

namespace desktop::kernel::boot {

// Physical address of the flattened devicetree, as start.S received it in x0. Everything this
// machine knows about itself beyond the two addresses hard-wired into the boot page tables has to
// come out of here: how much memory there is, where the interrupt controller lives, what the timer
// is wired to. Nothing reads it yet.
static const FdtHeader *Devicetree;
static physaddr_t DevicetreePhysical;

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
  markPageRangeInUse(DevicetreePhysical, __builtin_bswap32(Devicetree->totalSize));
}

// The interrupt controller, where the devicetree says it is. The first register window is the
// distributor and the second the redistributors; the node is matched on its compatible string
// rather than on an address, so a board with the controller somewhere else needs nothing here.
static void initializeInterruptController() {
  MemoryRange windows[4];
  auto count = devicetreeRegisters(Devicetree, "arm,gic-v3", windows, countof(windows));
  if (count < 2) {
    panic("The devicetree describes no GICv3");
  }

  desktop::kernel::initializeInterruptController(windows[0].start, windows[1].start);
}

// The generic timer, on whichever interrupt the board wired it to. The devicetree lists four, in
// the order the arm,armv8-timer binding fixes: secure physical, non-secure physical, virtual and
// hypervisor. The kernel runs at EL1 and owns the second.
static void initializeTimer() {
  unsigned interrupts[4];
  auto count = devicetreeInterrupts(Devicetree, "arm,armv8-timer", interrupts, countof(interrupts));
  if (count < 2) {
    panic("The devicetree describes no generic timer");
  }

  desktop::kernel::initializeTimer(interrupts[1]);
}

// Wall time, from the PL031. One 32-bit read gives seconds since the epoch, which is the whole of
// what this board offers and a great deal less work than the PC's CMOS, where the same answer has
// to be assembled out of BCD fields and read twice to catch it changing underneath.
//
// Optional: a board without one keeps a clock that runs from boot, which is what every caller of
// getRealtimeClock already has to tolerate before this point in boot anyway.
static void initializeRealtimeClock() {
  MemoryRange window;
  if (devicetreeRegisters(Devicetree, "arm,pl031", &window, 1) < 1) {
    DbgPrintf("No real time clock; wall time will run from boot");
    return;
  }

  auto seconds = *static_cast<volatile const uint32_t *>(deviceAddress(window.start));
  RealtimeClockOffset = seconds * 1000000UL - getMonotonicTicks();
  DbgPrintf("Real time clock reads %u seconds since the epoch", seconds);
}

int initializationThread(void *context) {
  console::setForegroundColor(Color::kBrightWhite);
  DbgPrintf("Desktop has booted");

  // Nothing to hand control to yet: user space is not built for this architecture, so there is no
  // loader to start. The scheduler runs, the idle thread runs, and the timer preempts them both.
  DbgPrintf("aarch64 has no user space yet; the system idles from here.");
  return 0;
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

  DevicetreePhysical = virtualAddressToPhysical(Devicetree);

  parseMemoryMap();

  // The devicetree has been reached so far through the block descriptors start.S came up on, and
  // the address space initializeMemory is about to build does not carry them: the kernel's gigabyte
  // is remapped from the program headers, and the blob is not in one of those. The direct map does
  // survive, and it exists from the moment the page database was built a few lines ago, so that is
  // where the blob is read from for the rest of boot.
  //
  // The PC has the same problem with its multiboot structure and solves it the same way, a little
  // later -- see the top of initializationThread in kernel/machine/pc/main.cpp.
  Devicetree = static_cast<const FdtHeader *>(physicalAddressToVirtual(DevicetreePhysical));

  markKernelPages();
  markDevicetreePages();

  initializeMemory();

  // Everything from here on is running on the kernel's own address space rather than on the block
  // descriptors start.S came up with.
  console::initialize();
  printf("Desktop Operating System\n");
  printf("Copyright (C) Andrew Harper\n\n");

  initializeInterruptController();
  initializeTimer();
  initializeRealtimeClock();

  initializeKernel();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
