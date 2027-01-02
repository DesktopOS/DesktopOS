/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include "dart.h"
#include "smmu_v3.h"
#include <arch/aic.h>
#include <arch/gic.h>
#include <arch/hyp.h>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <arch/time.h>
#include <kernel/console.h>
#include <kernel/device.h>
#include <kernel/interrupt.h>
#include <kernel/layout.h>
#include <kernel/placement.h>
#include <kernel/processor.h>
#include <kernel/random.h>

char **__environ;

namespace desktop::kernel::boot {

// The flattened devicetree, whose physical address start.S received in x0. Everything about this
// machine (memory, serial port, interrupt controller, timer) comes from here.
static const FdtHeader *Devicetree;
static physaddr_t DevicetreePhysical;

// The boot archive's location, from -initrd. Read from the devicetree before the memory manager
// exists, since its pages must be marked in use before anything allocates; the contents are not
// read until initializationThread, when they can be mapped.
static MemoryRange BootArchiveRange;

// The whole ramdisk, of which the archive is the first part.
static MemoryRange Ramdisk;

// The disks that came behind it in the ramdisk, which the machine keeps in memory for as long as it
// runs.
static MemoryRange RamDisks[kMaxRamDisks];
static size_t RamDiskCount;

// The screen the boot loader left lit, which the kernel draws its console on until a display driver
// has it. Its size is zero if there is none.
static MemoryRange Screen;
static FramebufferLayout ScreenLayout;

// The loader process's initial thread, suspended. The thread holds the process, which holds its
// address space, so this is the only reference boot needs.
static ThreadRef LoaderThread;

// The identity map only exists to carry execution across enabling the MMU, and start.S is long past
// that. Leaving TTBR0 loaded would make the low half a writable, executable alias of physical
// memory, so null dereferences would succeed instead of faulting.
//
// The kernel's root takes its place, whose lower half is empty. Zero would name physical address 0
// as a table, and a processor may walk its tables at any time. A Mac has no memory there and stops.
static void releaseIdentityMap() {
  uint64_t root;
  asm volatile("mrs %0, ttbr1_el1\n"
               "msr ttbr0_el1, %0\n"
               "isb\n"
               "dsb ish\n"
               "tlbi vmalle1\n"
               "dsb ish\n"
               "isb"
               : "=&r"(root)::"memory");
}

static MemoryRange devicetreeRange() {
  return {DevicetreePhysical, __builtin_bswap32(Devicetree->totalSize)};
}

// The GPU of an M1 Pro, Max or Ultra.
static constexpr char kMacGpu[] = "apple,agx-g13x";

// Marks the pages from `start` to `end` as the kernel's, but for those of the ranges in `except`.
static void reserveOutside(physaddr_t start, physaddr_t end, const MemoryRange *except,
                           size_t count) {
  if (!count) {
    if (start < end) {
      markPageRangeInUse(start, end - start);
    }
    return;
  }

  auto from = alignDown(except->start, kPageSize);
  auto to = alignUp(except->start + except->size, kPageSize);
  reserveOutside(start, std::min(end, from), except + 1, count - 1);
  reserveOutside(std::max(start, to), end, except + 1, count - 1);
}

// Reads the memory map from the devicetree, and what the firmware reserved of it.
static void describeMemory() {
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

  // Firmware reservations. One may lie outside every bank, as a device's own memory can, and then
  // there is nothing here to keep it from.
  static MemoryRange reserved[kMaxMemoryRanges];
  auto reservations = devicetreeReservations(Devicetree, reserved, countof(reserved));
  if (reservations > countof(reserved)) {
    panic("The devicetree reserves more ranges than this kernel expects");
  }

  // A boot loader may list what it passes, as m1n1 does the ramdisk and the tree, and a page
  // reserved is not a device's. markBootArchivePages has seen to the ramdisk, and the tree stays
  // where it is as a device, which the Devicetree service reads. Of what the loader set aside for
  // other devices only a Mac's GPU's is its driver's to read and write: the tables the GPU's
  // firmware and the driver share, and what the loader measured for them. The rest is firmware's.
  constexpr size_t kGpuRegions = 8;
  auto tree = devicetreeRange();
  MemoryRange passed[2 + kGpuRegions] = {Ramdisk, tree};
  markDevicePages(tree.start, tree.size);
  auto regions = devicetreeMemoryRegions(Devicetree, kMacGpu, passed + 2, kGpuRegions);
  if (regions > kGpuRegions) {
    panic("The devicetree gives the GPU more memory regions than this kernel expects");
  }
  // m1n1 lists each of them as a bank of its own, after the rest. U-Boot hands on only the first
  // four banks, so they are added again, which changes nothing where they are there.
  for (size_t i = 0; i < regions; ++i) {
    if (count == countof(banks)) {
      panic("The devicetree describes more memory banks than this kernel expects");
    }
    banks[count++] = passed[2 + i];
    markDevicePages(passed[2 + i].start, passed[2 + i].size);
  }
  for (size_t i = 0; i < reservations; ++i) {
    DbgPrintf("Firmware reservation %lx-%lx", reserved[i].start,
              reserved[i].start + reserved[i].size);
    for (size_t bank = 0; bank < count; ++bank) {
      auto start = std::max(reserved[i].start, banks[bank].start);
      auto end =
          std::min(reserved[i].start + reserved[i].size, banks[bank].start + banks[bank].size);
      reserveOutside(start, end, passed, 2 + regions);
    }
  }

  // One region per bank, so a board whose RAM starts a gigabyte up pays nothing for the gigabyte
  // below. The database splits banks that cross 4 GB itself.
  initializePageDatabase(banks, count);
}

// Reserves the disks behind the boot archive, and takes what is theirs off the archive's range. An
// archive that is not one is left for loadBootArchive to report.
static void markRamDiskPages() {
  auto read = [](uint64_t offset) {
    return mapBootMemory(BootArchiveRange.start + offset, kPageSize);
  };
  auto length = (BootArchiveRange.size >= kPageSize) ? BootArchive::length(read(0), kPageSize) : 0;
  auto offset = alignUp(length, kPageSize);
  if (!length || (BootArchiveRange.size < offset + kPageSize)) {
    return;
  }

  auto &list = *static_cast<const RamDiskList *>(read(offset));
  if (memcmp(list.magic, kRamDiskListMagic, sizeof(list.magic))) {
    return;
  }

  auto left = BootArchiveRange.size;
  BootArchiveRange.size = offset + kPageSize;
  offset += kPageSize;
  left -= offset;
  for (auto size : list.sizes) {
    if (!size) {
      break;
    }
    if ((size > left) || (size % kRamDiskBlockSize)) {
      panic("The ramdisk is cut short or damaged");
    }

    auto &disk = RamDisks[RamDiskCount++];
    disk = {BootArchiveRange.start + offset, size};
    DbgPrintf("RAM disk at %lx, %lu KB", disk.start, disk.size / 0x400);
    markDevicePages(disk.start, disk.size);

    auto taken = std::min(alignUp(size, kPageSize), left);
    offset += taken;
    left -= taken;
  }
}

// Reserves the boot archive. These pages later become a pageset, so they stay in use for as long as
// the system can read what it booted from, not just during boot.
static void markBootArchivePages() {
  if (!devicetreeInitrd(Devicetree, &BootArchiveRange)) {
    DbgPrintf("No boot archive; the system will idle once it has booted");
    return;
  }

  // Its pages become a pageset, so it has to have them to itself.
  if (BootArchiveRange.start % kPageSize) {
    panic("The boot loader did not put the ramdisk at the start of a page");
  }

  Ramdisk = BootArchiveRange;
  markRamDiskPages();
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

// Has what is behind PCI mapped as PCI's writes work (isPosted), before anything maps any of it.
static void describePciWindows() {
  MemoryRange windows[8];
  auto count = devicetreePciWindows(Devicetree, windows, countof(windows));
  for (size_t i = 0; i < std::min(count, countof(windows)); ++i) {
    addPostedWindow(windows[i].start, windows[i].size);
  }
}

// Finds the interrupt controller in the devicetree and starts its driver. The node is matched by
// compatible string rather than address, so boards with the controller elsewhere need nothing here.
// A GICv3's first register window is the distributor and the second the redistributors. An AIC2's
// are its registers and the one events are read from.
static void initializeInterruptController() {
  MemoryRange windows[4];
  auto generic = devicetreeRegisters(Devicetree, "arm,gic-v3", windows, countof(windows)) >= 2;
  if (generic) {
    initializeGic(windows[0], windows[1]);
  } else if (devicetreeRegisters(Devicetree, "apple,aic2", windows, countof(windows)) >= 2) {
    initializeAic(windows[0], windows[1]);
  } else {
    panic("The devicetree describes no interrupt controller this kernel has a driver for");
  }

  MessageInterruptDescription messages;
  if (!devicetreeMessageInterrupts(Devicetree, messages)) {
    return;
  }

  auto started = false;
  if (messages.kind == MessageInterruptKind::kV2m) {
    started = initializeV2m(messages.registers);
  } else if (messages.kind == MessageInterruptKind::kPorts) {
    started = initializePortMessages(messages.firstInterrupt, messages.interruptCount);
  } else if (generic) {
    started = initializeIts(messages.registers, windows[1], messages.requesterBase,
                            messages.deviceBase, messages.requesterCount, messages.requesterMask);
  }

  if (!started) {
    DbgPrintf("The message interrupt controller could not be initialized; PCI message interrupts "
              "are unavailable");
  }
}

// Initializes the generic timer on whichever interrupt the board wired it to. The kernel runs at
// EL1 and uses the virtual timer, or the physical one if it has EL2 and the virtual timer is its
// guests'.
static void initializeTimer() {
  auto physical = desktop::kernel::HypervisorPresent != 0;
  unsigned interrupt = 0;
  if (!devicetreeTimer(Devicetree, physical, interrupt)) {
    panic("The devicetree describes no generic timer");
  }

  desktop::kernel::initializeTimer(interrupt, physical);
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

  auto seconds =
      *reinterpret_cast<volatile const uint32_t *>(mapDeviceRegisters(window.start, window.size));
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
  static ProcessorDescription processors[kMaxProcessors];
  auto count = devicetreeProcessors(Devicetree, processors, countof(processors));
  if (!count) {
    panic("The devicetree describes no processors");
  }

  if (count > countof(processors)) {
    DbgPrintf("The devicetree describes %zu processors; using the first %zu", count,
              countof(processors));
    count = countof(processors);
  }

  desktop::kernel::boot::startProcessors(processors, count);

  static SpeedDescription speeds[8];
  auto clusters = std::min(devicetreeSpeeds(Devicetree, speeds, countof(speeds)), countof(speeds));
  initializePerformance(processors, count, speeds, clusters);
  initializeIdle(processors, count);
}

// What stops and restarts the machine, and starts its processors: PSCI, or on a Mac, which has
// none, its watchdog. Before anything can panic with a machine worth restarting.
static void initializePowerControl() {
  bool hypervisorCall = false;
  uint32_t cpuOn = 0xc4000003;
  if (devicetreePsci(Devicetree, hypervisorCall, cpuOn)) {
    setPsci(hypervisorCall, cpuOn);
  }

  MemoryRange watchdog;
  if (devicetreeRegisters(Devicetree, "apple,wdt", &watchdog, 1) >= 1) {
    initializeWatchdog(watchdog);
  }
}

// Finds the GPU whose MMU listens to the processors' invalidations, whose driver then has a call
// for them. The ones it listens to came with FEAT_TLBIOS (ID_AA64ISAR0_EL1.TLB, bits 59:56).
static void findSharedTlb() {
  uint64_t features;
  asm volatile("mrs %0, id_aa64isar0_el1" : "=r"(features));
  MemoryRange window{};
  if (((features >> 56) & 0xf) && devicetreeRegisters(Devicetree, kMacGpu, &window, 1)) {
    SharedTlbDevice = window.start;
  }
}

// Starts the IOMMUs the devicetree puts in front of PCI and a Mac's USB controllers, before the
// first user process and after message interrupts, whose doorbell each translated device needs
// mapped or left out. See kernel/iommu.md.
static void startIommus() {
  IommuDescription iommus;
  if (devicetreeIommus(Devicetree, iommus)) {
    smmuv3::start(iommus);
    dart::start(iommus);
  } else {
    DbgPrintf("The devicetree describes no IOMMU the kernel drives");
  }
}

// Builds the device table for user space. Done here rather than in startup() because the builder
// uses the kernel heap, and nothing before this needs it: the table is read by the first program,
// not the kernel.
void buildDeviceTable() {
  DeviceTableBuilder builder;
  devicetreeDevices(Devicetree, devicetreeRange(), builder);
  for (unsigned i = 0; i < RamDiskCount; ++i) {
    builder.addRamDisk(i, RamDisks[i].start, RamDisks[i].size);
  }
  if (!builder.build()) {
    DbgPrintf("No device table; no drivers will start");
  }
}

bool bootSource(desktop::SystemBootSource &source) {
  return devicetreeBootSource(Devicetree, source);
}

int initializationThread(void *context) {
  loadBootArchive();
  startProcessors();
  initializePlacement();
  findSharedTlb();
  startIommus();
  buildDeviceTable();

#ifdef DBG
  interruptSelfTest();
  randomSelfTest();
  wakeupPreemptionSelfTest();
  fairSchedulingSelfTest();
  prioritySelfTest();
  placementSelfTest();
  performanceSelfTest();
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
//
// The serial port is found here too, since the gigabyte it is in goes into the layout. With none,
// that is the first gigabyte, which holds devices on most boards.
uintptr_t placeKernel(uintptr_t devicetree, uint64_t imagePhysical) {
  LayoutEntropy entropy;
  auto randomize = true;
  ConsoleDescription console;

  if (auto fdt = mapDevicetree(devicetree)) {
    devicetreeConsole(fdt, console);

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

  mapEarlyDevices(console.registers);
  selectConsole(console);

  for (unsigned word = 0; word < 4; ++word) {
    uint64_t value;
    if (processorRandom(value)) {
      entropy.addWord(value, kLayoutFromProcessor);
    }
  }

  uint64_t counter;
  asm volatile("mrs %0, cntpct_el0" : "=r"(counter));
  entropy.addWord(counter, kLayoutFromCounter);

  return layoutKernel(entropy, imagePhysical, randomize);
}

void startup(uintptr_t devicetree) {
  initializeExceptionHandling();
  initializeDebugging();
  releaseIdentityMap();

  DbgPrintf("Desktop Operating System " DESKTOP_VERSION);
  DbgPrintf("Copyright (C) Andrew Harper");
  reportKernelLayout();

  Devicetree = mapDevicetree(devicetree);
  if (!Devicetree) {
    panic("The boot loader did not supply a devicetree");
  }

  DevicetreePhysical = devicetree;
  DbgPrintf("Kernel loaded at %lx; devicetree at %lx, %u bytes", Layout.imagePhysical,
            DevicetreePhysical, __builtin_bswap32(Devicetree->totalSize));

  // Read the command line first, since it sets the log level for the rest of boot.
  const char *arguments = nullptr;
  size_t argumentsLength = 0;
  if (devicetreeBootArguments(Devicetree, arguments, argumentsLength)) {
    setCommandLine(arguments, argumentsLength);
    debugUsePort(commandLineNumber("serial", 1));
  }

  // Then the screen, since a machine may have no other way to say why it stopped.
  if (devicetreeFramebuffer(Devicetree, Screen, ScreenLayout)) {
    consoleInitialize(archMapBootAperture(Screen.start, Screen.size), ScreenLayout);
    DbgPrintf("Screen: %ux%u, stride %u at %lx", ScreenLayout.width, ScreenLayout.height,
              ScreenLayout.stride, Screen.start);
  } else {
    Screen = {};
  }

  reserveKernelImage();
  markBootArchivePages();
  describeMemory();

  // Until now the devicetree has been reached through the boot page tables, which the address space
  // initializeMemory builds does not keep. The direct map survives and has existed since the page
  // database was built above, so the blob is read through it from now on.
  //
  // The PC solves the same problem for its multiboot structure the same way, slightly later; see
  // the top of initializationThread in kernel/machine/pc/main.cpp.
  Devicetree = static_cast<const FdtHeader *>(physicalAddressToVirtual(DevicetreePhysical));

  // The screen is reached through them too, and has no other mapping until there is a pool to take
  // one from.
  consoleUnmap();
  initializeMemory();
  if (Screen.size) {
    consoleInitialize(mapIoSpace(Screen.start, Screen.size, MemoryPermissions::kReadWrite,
                                 MemoryCache::kWriteCombining),
                      ScreenLayout);
  }

  // From here on the kernel runs on its own address space rather than the boot page tables.
  printf("Desktop Operating System " DESKTOP_VERSION "\n");
  printf("Copyright (C) Andrew Harper\n\n");

  describePciWindows();
  initializePowerControl();
  initializeInterruptController();
  initializeTimer();
  initializeRealtimeClock();

  initializeKernel();
  initializeRandom();
  addDevicetreeSeed();
  eraseDevicetreeSeeds(Devicetree);
  seedStackGuard();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
