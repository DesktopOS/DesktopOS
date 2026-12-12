/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include "smmu_v3.h"
#include <arch/gic.h>
#include <arch/hyp.h>
#include <arch/pte.h>
#include <arch/time.h>
#include <kernel/interrupt.h>
#include <kernel/layout.h>
#include <kernel/placement.h>
#include <kernel/processor.h>
#include <kernel/random.h>

char **__environ;

namespace desktop::kernel::boot {

// Physical address of the flattened devicetree, as start.S received it in x0. Beyond the two
// addresses hard-wired into the boot page tables, everything about this machine (memory, interrupt
// controller, timer) comes from here.
static const FdtHeader *Devicetree;
static physaddr_t DevicetreePhysical;

// The boot archive's location, from -initrd. Read from the devicetree before the memory manager
// exists, since its pages must be marked in use before anything allocates; the contents are not
// read until initializationThread, when they can be mapped.
static MemoryRange BootArchiveRange;

// The loader process's initial thread, suspended. The thread holds the process, which holds its
// address space, so this is the only reference boot needs.
static ThreadRef LoaderThread;

// The identity map only exists to carry execution across enabling the MMU, and start.S is long past
// that. Leaving TTBR0 loaded would make the low half a writable, executable alias of physical
// memory, so null dereferences would succeed instead of faulting.
static void releaseIdentityMap() {
  asm volatile("msr ttbr0_el1, xzr\n"
               "dsb ish\n"
               "tlbi vmalle1\n"
               "dsb ish\n"
               "isb" ::
                   : "memory");
}

// Reads the memory map from the devicetree (the counterpart of the PC's multiboot tags).
void parseMemoryMap() {
  // Static, as in memory/init.cpp and memory/physical_test.cpp: kMaxMemoryRanges entries is too
  // much for the boot stack. Boot is single-threaded and runs this once.
  static MemoryRange banks[kMaxMemoryRanges];
  auto count = devicetreeMemory(Devicetree, banks, countof(banks));
  if (!count) {
    panic("The devicetree describes no memory");
  }

  if (count > countof(banks)) {
    panic("The devicetree describes more memory banks than this kernel expects");
  }

  for (size_t i = 0; i < count; ++i) {
    DbgPrintf("Memory bank %lx-%lx (%lu MB)", banks[i].start, banks[i].start + banks[i].size,
              banks[i].size / 0x100000);
  }

  // One region per bank, so a board whose RAM starts a gigabyte up pays nothing for the gigabyte
  // below. The database splits banks that cross 4 GB itself.
  initializePageDatabase(banks, count);

  // Firmware reservations. Applied after the database exists, since a page can only be reserved
  // once it is known.
  static MemoryRange reserved[kMaxMemoryRanges];
  auto reservations = devicetreeReservations(Devicetree, reserved, countof(reserved));
  if (reservations > countof(reserved)) {
    panic("The devicetree reserves more ranges than this kernel expects");
  }

  for (size_t i = 0; i < reservations; ++i) {
    DbgPrintf("Firmware reservation %lx-%lx", reserved[i].start,
              reserved[i].start + reserved[i].size);
    markPageRangeInUse(reserved[i].start, reserved[i].size);
  }
}

// Reserves the kernel image, using the program headers rather than linker symbols: they agree, but
// the memory manager maps from the headers shortly after, so using one source keeps them
// consistent.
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

// Reserves the devicetree, which QEMU leaves in RAM below the kernel. Nothing has copied it, and
// the memory map was just read from it.
static void markDevicetreePages() {
  markPageRangeInUse(DevicetreePhysical, __builtin_bswap32(Devicetree->totalSize));
}

// Reserves the boot archive. These pages later become a pageset, so they stay in use for as long as
// the system can read what it booted from, not just during boot.
static void markBootArchivePages() {
  if (!devicetreeInitrd(Devicetree, &BootArchiveRange)) {
    DbgPrintf("No boot archive; the system will idle once it has booted");
    return;
  }

  DbgPrintf("Boot archive at %lx, %lu KB", BootArchiveRange.start, BootArchiveRange.size / 0x400);
  markPageRangeInUse(BootArchiveRange.start, BootArchiveRange.size);
}

// Starts the Loader from the boot archive (the counterpart of the PC's Multiboot module). It is the
// only image the kernel starts and the only one it knows by name; the rest of the archive is the
// Loader's business.
static void loadBootArchive() {
  if (!BootArchiveRange.size) {
    return;
  }

  auto address =
      mapIoSpace(BootArchiveRange.start, BootArchiveRange.size, MemoryPermissions::kRead);

  BootArchive archive(address, BootArchiveRange.size);
  if (!archive) {
    panic(bootArchiveStatusMessage(archive.status()));
  }

  BootArchive::File loader;
  if (!archive.find("/Desktop/Services/Loader", loader)) {
    panic("The boot archive does not contain /Desktop/Services/Loader");
  }

  // Build the process now rather than keeping the image: loading copies every segment into the new
  // address space, so the archive mapping can be released below. The thread starts suspended and is
  // started once the rest of the machine is up.
  LoaderThread =
      loadInitialProcess(std::string(loader.name.data(), loader.name.size()), loader.data);

  // Unmap the kernel's view of the archive. The pages stay in use: they become a pageset so
  // programs can read what the system booted from. This costs only the archive's size, since it is
  // the copy the boot loader already placed.
  unmapIoSpace(address);
  BootArchivePageset =
      Pageset::createPhysical(BootArchiveRange.start, alignUp(BootArchiveRange.size, kPageSize));
}

// Initializes the interrupt controller from the devicetree. The first register window is the
// distributor and the second the redistributors; the node is matched by compatible string rather
// than address, so boards with the controller elsewhere need nothing here.
static void initializeInterruptController() {
  MemoryRange windows[4];
  auto count = devicetreeRegisters(Devicetree, "arm,gic-v3", windows, countof(windows));
  if (count < 2) {
    panic("The devicetree describes no GICv3");
  }

  desktop::kernel::initializeInterruptController(windows[0].start, windows[1].start);

  MessageInterruptDescription messages;
  if (!devicetreeMessageInterrupts(Devicetree, messages)) {
    return;
  }

  auto started = (messages.kind == MessageInterruptKind::kIts)
                     ? desktop::kernel::initializeMessageInterruptController(
                           messages.registers.start, windows[1].start, messages.requesterBase,
                           messages.deviceBase, messages.requesterCount, messages.requesterMask)
                     : desktop::kernel::initializeV2mMessageInterrupts(messages.registers.start);

  if (!started) {
    DbgPrintf("The message interrupt controller could not be initialized; PCI message interrupts "
              "are unavailable");
  }
}

// Initializes the generic timer on whichever interrupt the board wired it to. The devicetree lists
// four in the order the arm,armv8-timer binding defines (secure physical, non-secure physical,
// virtual, hypervisor); the kernel runs at EL1 and uses the virtual timer, the third, or the
// non-secure physical one, the second, if it has EL2 and the virtual timer is its guests'.
static void initializeTimer() {
  unsigned interrupts[4];
  auto count = devicetreeInterrupts(Devicetree, "arm,armv8-timer", interrupts, countof(interrupts));
  if (count < 3) {
    panic("The devicetree describes no generic timer");
  }

  auto physical = desktop::kernel::HypervisorPresent != 0;
  desktop::kernel::initializeTimer(interrupts[physical ? 1 : 2], physical);
}

// Wall time from the PL031, which reports seconds since the epoch in one 32-bit read (unlike the
// PC's CMOS, which needs BCD decoding and two reads to catch a change).
//
// Optional: without one, the clock runs from boot, which callers of getRealtimeClock must already
// tolerate early in boot.
static void initializeRealtimeClock() {
  MemoryRange window;
  if (devicetreeRegisters(Devicetree, "arm,pl031", &window, 1) < 1) {
    DbgPrintf("No real time clock; wall time will run from boot");
    return;
  }

  auto seconds = *static_cast<volatile const uint32_t *>(deviceAddress(window.start));
  setRealtimeClock(seconds * 1000000UL);
  DbgPrintf("Real time clock reads %u seconds since the epoch", seconds);
}

// Seeds the random generator from /chosen/rng-seed, which QEMU's virt board fills. The board's
// default core has no RNDR, so this seeds the generator before the first process is built.
static void addDevicetreeSeed() {
  const uint8_t *seed = nullptr;
  size_t length = 0;
  if (!devicetreeRandomSeed(Devicetree, seed, length)) {
    DbgPrintf("The devicetree carries no random seed");
    return;
  }

  randomAdd(seed, length, 8 * length);

  // Clear the seed in the blob, which stays in memory for the life of the system. The direct map it
  // is read through is writable.
  memset(const_cast<uint8_t *>(seed), 0, length);
  DbgPrintf("Random: %zu bytes from the devicetree; %s", length,
            randomSeeded() ? "seeded" : "waiting for a source");
}

// Starts every other processor the devicetree describes. Done here rather than in startup(), as on
// the PC: a starting processor needs to allocate, take locks and reach the scheduler, which only
// exist once the process manager is running.
static void startProcessors() {
  uint64_t affinities[8];
  auto count = devicetreeProcessors(Devicetree, affinities, countof(affinities));
  if (!count) {
    panic("The devicetree describes no processors");
  }

  if (count > countof(affinities)) {
    DbgPrintf("The devicetree describes %zu processors; using the first %zu", count,
              countof(affinities));
    count = countof(affinities);
  }

  bool hypervisorCall = false;
  uint32_t cpuOn = 0;
  if (!devicetreePsci(Devicetree, hypervisorCall, cpuOn)) {
    DbgPrintf("The devicetree describes no PSCI; running on one processor");
    return;
  }

  desktop::kernel::boot::startProcessors(affinities, count, hypervisorCall, cpuOn);
}

// Turns on the SMMUv3 units the devicetree describes, before the first user process and after
// message interrupts, whose doorbell each translated device needs mapped. See
// kernel/iommu.md.
static void startIommus() {
  IommuDescription iommus;
  if (devicetreeIommus(Devicetree, iommus)) {
    smmuv3::start(iommus);
  } else {
    DbgPrintf("The devicetree describes no SMMUv3");
  }
}

// Builds the device table from the devicetree for user space. Done here rather than in startup()
// because the builder uses the kernel heap, and nothing before this needs it: the table is read by
// the first program, not the kernel.
void buildDeviceTable() {
  DeviceTableBuilder builder;
  auto found = devicetreeDevices(Devicetree, builder);

  DbgPrintf("The devicetree describes %llu devices", static_cast<unsigned long long>(found));
  if (!builder.build()) {
    DbgPrintf("No device table; no drivers will start");
  }
}

// The arm64 Linux boot protocol says nothing about where the image came from, and nothing counts
// its boots.
bool bootSource(desktop::SystemBootSource &) { return false; }

int initializationThread(void *context) {
  loadBootArchive();
  startProcessors();
  initializePlacement();
  startIommus();
  buildDeviceTable();

#ifdef DBG
  interruptSelfTest();
  randomSelfTest();
  wakeupPreemptionSelfTest();
  fairSchedulingSelfTest();
  prioritySelfTest();
  placementSelfTest();
#endif

  startLockupWatchdog();

  DbgPrintf("Desktop has booted");

  // Hand control to user mode.
  if (LoaderThread) {
    DbgPrintf("Starting the loader process");
    LoaderThread->start();

    // Drop this reference once it is running, since start took its own. Keeping it would keep the
    // whole loader process alive after it exits (its kernel stack, handle table and address space),
    // none of which boot needs.
    LoaderThread = nullptr;
  } else {
    DbgPrintf("No loader to start; idling");
  }

  return 0;
}

// Gathers what the kernel's layout is drawn from (kernel/layout.md): the devicetree's kaslr-seed,
// which QEMU provides, its rng-seed, RNDR where the processor has it, and the counter. The
// kaslr-seed is cleared once read, since the blob stays in memory. The command line is read for
// aslr=0 first.
uintptr_t placeKernel(uintptr_t devicetree) {
  LayoutEntropy entropy;
  auto randomize = true;

  if (auto fdt = locateDevicetree(devicetree)) {
    const char *arguments = nullptr;
    size_t argumentsLength = 0;
    if (devicetreeBootArguments(fdt, arguments, argumentsLength)) {
      randomize = commandLineNumber(arguments, argumentsLength, "aslr", 1) != 0;
    }

    const uint8_t *seed = nullptr;
    size_t length = 0;
    if (devicetreeLayoutSeed(fdt, seed, length)) {
      entropy.add(seed, length, kLayoutFromFirmware);
      memset(const_cast<uint8_t *>(seed), 0, length);
    }

    // The generator mixes this in too once it exists, keyed differently.
    if (devicetreeRandomSeed(fdt, seed, length)) {
      entropy.add(seed, length, kLayoutFromFirmware);
    }
  }

  for (unsigned word = 0; word < 4; ++word) {
    uint64_t value;
    if (processorRandom(value)) {
      entropy.addWord(value, kLayoutFromProcessor);
    }
  }

  uint64_t counter;
  asm volatile("mrs %0, cntpct_el0" : "=r"(counter));
  entropy.addWord(counter, kLayoutFromCounter);

  return layoutKernel(entropy, randomize);
}

void startup(uintptr_t devicetree) {
  initializeExceptionHandling();
  initializeDebugging();
  releaseIdentityMap();

  DbgPrintf("Desktop Operating System " DESKTOP_VERSION);
  DbgPrintf("Copyright (C) Andrew Harper");
  reportKernelLayout();

  Devicetree = findDevicetree(devicetree);
  if (!Devicetree) {
    panic("The boot loader did not supply a devicetree");
  }

  DevicetreePhysical = bootVirtualToPhysical(Devicetree);

  // Read the command line first, since it sets the log level for the rest of boot.
  const char *arguments = nullptr;
  size_t argumentsLength = 0;
  if (devicetreeBootArguments(Devicetree, arguments, argumentsLength)) {
    setCommandLine(arguments, argumentsLength);
  }

  parseMemoryMap();

  // Until now the devicetree has been reached through start.S's block descriptors, which the
  // address space initializeMemory builds does not keep: the kernel's gigabyte is remapped from the
  // program headers, and the blob is not in one. The direct map survives and has existed since the
  // page database was built above, so the blob is read through it from now on.
  //
  // The PC solves the same problem for its multiboot structure the same way, slightly later; see
  // the top of initializationThread in kernel/machine/pc/main.cpp.
  Devicetree = static_cast<const FdtHeader *>(physicalAddressToVirtual(DevicetreePhysical));

  markKernelPages();
  markDevicetreePages();
  markBootArchivePages();

  initializeMemory();

  // From here on the kernel runs on its own address space rather than start.S's block descriptors.
  printf("Desktop Operating System " DESKTOP_VERSION "\n");
  printf("Copyright (C) Andrew Harper\n\n");

  initializeInterruptController();
  initializeTimer();
  initializeRealtimeClock();

  initializeKernel();
  initializeRandom();
  addDevicetreeSeed();
  seedStackGuard();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
