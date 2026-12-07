/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "amd_vi.h"
#include "boot_int.h"
#include "chipset.h"
#include "panic_record.h"
#include "panic_variables.h"
#include <kernel/interrupt.h>
#include <kernel/layout.h>
#include <kernel/placement.h>
#include <kernel/processor.h>
#include <kernel/random.h>
#include <machine/firmware_tables.h>

char **__environ;

namespace desktop::kernel::boot {

// The EFI loader's BootInfo, copied rather than read in place. It is only a couple of kilobytes,
// and copying lets the page holding it be freed with the rest of the loader's memory.
static BootInfo Boot;

static void clearRandomSeed(volatile uint8_t *seed) {
  for (size_t i = 0; i < sizeof(Boot.randomSeed); ++i) {
    seed[i] = 0;
  }
}

static void addFirmwareSeed() {
  if (Boot.size < offsetof(BootInfo, randomSeed) + sizeof(Boot.randomSeed)) {
    DbgPrintf("Random: the boot loader provided no firmware seed field");
    return;
  }

  if (!Boot.randomSeedStatus && Boot.randomSeedSize == sizeof(Boot.randomSeed)) {
    randomAdd(Boot.randomSeed, sizeof(Boot.randomSeed), 8 * sizeof(Boot.randomSeed));
  }
  clearRandomSeed(Boot.randomSeed);
  DbgPrintf("Random: firmware status %llx, %u seed bytes; %s",
            static_cast<unsigned long long>(Boot.randomSeedStatus), Boot.randomSeedSize,
            randomSeeded() ? "seeded" : "waiting for a source");
  Boot.randomSeedSize = 0;
}

static_assert(sizeof(BootRange) == sizeof(MemoryRange) &&
                  offsetof(BootRange, start) == offsetof(MemoryRange, start) &&
                  offsetof(BootRange, size) == offsetof(MemoryRange, size),
              "A BootRange has to be a MemoryRange, since the loader writes one and the page "
              "database reads the other");

static_assert(kBootInfoMaxRanges == kMaxMemoryRanges,
              "The loader and the page database have to agree on how many ranges fit");

// Reserves the loader's own allocations. They are reported as usable because the kernel image and
// boot archive are among them, and the page database must know about a page before it can be
// reserved, so the ones that must not be handed out are listed here. The image, archive and RAM
// disks are not: each is reserved from its exact extent (the program headers, BootInfo::archiveBase
// and BootInfo::ramDisks). Nor is
// the AP trampoline, which archReserveBootPages reserves, although the loader must allocate it so
// its pages reach the database.
static void markLoaderPages() {
  for (uint32_t i = 0; i < Boot.reservedCount; ++i) {
    DbgPrintf("Marking loader allocation at %llx, size %llx",
              static_cast<unsigned long long>(Boot.reserved[i].start),
              static_cast<unsigned long long>(Boot.reserved[i].size));
    markPageRangeInUse(Boot.reserved[i].start, Boot.reserved[i].size);
  }
}

static void markBootArchivePages() { markPageRangeInUse(Boot.archiveBase, Boot.archiveSize); }

// The disk images the loader placed in memory. Kept for the life of the system, since each is a
// device: buildDeviceTable publishes them, the Device Manager maps them and drivers/ramdisk serves
// them.
static void markRamDiskPages() {
  for (uint32_t i = 0; i < Boot.ramDiskCount; ++i) {
    DbgPrintf("RAM disk at %llx, size %llx",
              static_cast<unsigned long long>(Boot.ramDisks[i].start),
              static_cast<unsigned long long>(Boot.ramDisks[i].size));
    markDevicePages(Boot.ramDisks[i].start, Boot.ramDisks[i].size);
  }
}

// The kept log's pages, which the loader reserves where the last boot's are if it can. Never freed:
// the next boot reads them. Absent from a BootInfo written by a loader that predates them.
static bool hasKeptLog() {
  return (Boot.size >= offsetof(BootInfo, keptLogSize) + sizeof(Boot.keptLogSize)) &&
         Boot.keptLogSize;
}

// The text the last boot's panic wrote to firmware variables, which the loader read into pages that
// BootInfo::reserved lists, and whether it became the last boot's log. Absent from a BootInfo
// written by a loader that predates it.
static bool hasPanicText() {
  return (Boot.size >= offsetof(BootInfo, panicTextSize) + sizeof(Boot.panicTextSize)) &&
         Boot.panicTextSize;
}

static bool PanicTextTaken;

// The firmware variables the loader copied for drivers, which the Acpi service reads through its
// second register window. Kept for the life of the system, like a RAM disk. Absent from a BootInfo
// written by a loader that predates them.
static bool hasFirmwareVariables() {
  return (Boot.size >=
          offsetof(BootInfo, firmwareVariablesSize) + sizeof(Boot.firmwareVariablesSize)) &&
         Boot.firmwareVariablesSize;
}

static void markKeptLogPages() {
  if (hasKeptLog()) {
    markPageRangeInUse(Boot.keptLogBase, Boot.keptLogSize);
  }
}

// Refuses physical pagesets over the runtime services' memory, since a panic calls their
// SetVariable with every address mapped, and says whether a panic may: only when the loader found
// the table and SetVariable in that memory, and all of it is withheld. Before user space, which
// could otherwise map the memory first. See kernel/watchdog.md#the-panics-text.
static bool withholdRuntimeServices() {
  if ((Boot.size < offsetof(BootInfo, runtimeRanges) + sizeof(Boot.runtimeRanges)) ||
      !Boot.runtimeServices) {
    return false;
  }

  if (Boot.runtimeRangeCount > kBootInfoMaxRuntimeRanges) {
    panic("The boot loader described more runtime ranges than there is room for");
  }

  bool withheld = true;
  for (uint32_t i = 0; i < Boot.runtimeRangeCount; ++i) {
    withheld =
        withholdFirmwareRange(Boot.runtimeRanges[i].start, Boot.runtimeRanges[i].size) && withheld;
  }

  if (!Boot.runtimeContained) {
    printf("Panic text: the firmware's runtime services are not all in the memory it marks as "
           "theirs, so a panic keeps no text.\n");
    return false;
  }

  if (!withheld) {
    printf("Panic text: the firmware's runtime services are in more ranges than the kernel can "
           "withhold, so a panic keeps no text.\n");
    return false;
  }

  return true;
}

// The loader process's initial thread, suspended. The thread holds the process, which holds its
// address space, so this is the only reference boot needs.
static ThreadRef LoaderThread;

static void loadBootArchive() {
  void *address = mapIoSpace(Boot.archiveBase, Boot.archiveSize, MemoryPermissions::kRead);

  BootArchive archive(address, Boot.archiveSize);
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
      Pageset::createPhysical(Boot.archiveBase, alignUp(Boot.archiveSize, kPageSize));
}

static void markKernelPages() {
  for (int i = 0; i < KernelExecutable.ehdr()->e_phnum; ++i) {
    auto phdr = KernelExecutable.phdr(i);
    if (phdr->p_type == PT_LOAD) {
      if (phdr->p_paddr % kPageSize) {
        panic("The Desktop kernel is corrupt");
      }

      markPageRangeInUse(phdr->p_paddr, phdr->p_memsz);
    }
  }
}

// The ACPI root system description pointer, from the firmware's configuration table via the loader.
// Not searched for: AcpiFindRootPointer reads the BIOS data area and the region below 1 MB, and
// UEFI firmware need not leave a copy in either.
physaddr_t acpiRootPointer() { return Boot.acpiRsdp; }

bool bootSource(desktop::SystemBootSource &source) {
  if (Boot.size < offsetof(BootInfo, bootFlags) + sizeof(Boot.bootFlags)) {
    return false;
  }

  static_assert(sizeof(source.partition) == sizeof(Boot.bootPartition) &&
                sizeof(source.directory) == sizeof(Boot.bootDirectory) &&
                desktop::kBootUncounted == kBootUncounted &&
                desktop::kBootFellBack == kBootFellBack);
  memcpy(source.partition, Boot.bootPartition, sizeof(source.partition));
  memcpy(source.directory, Boot.bootDirectory, sizeof(source.directory));
  source.directory[sizeof(source.directory) - 1] = 0;
  source.triesLeft = Boot.bootTriesLeft;
  source.flags = Boot.bootFlags;
  return true;
}

bool bootFramebuffer(physaddr_t &base, uint64_t &size, FramebufferLayout &layout) {
  if (!Boot.framebufferBase || !Boot.framebuffer.valid(Boot.framebufferSize)) {
    return false;
  }

  base = Boot.framebufferBase;
  size = Boot.framebufferSize;
  layout = Boot.framebuffer;
  return true;
}

static void describeMemory() {
#ifdef DBG
  for (uint32_t i = 0; i < Boot.rangeCount; ++i) {
    DbgPrintf("%llx-%llx (%llu KB) Available",
              static_cast<unsigned long long>(Boot.ranges[i].start),
              static_cast<unsigned long long>(Boot.ranges[i].start + Boot.ranges[i].size),
              static_cast<unsigned long long>(Boot.ranges[i].size / 0x400));
  }
#endif

  // Anything the firmware did not describe as usable memory is simply not in a range.
  initializePageDatabase(reinterpret_cast<const MemoryRange *>(Boot.ranges), Boot.rangeCount);
}

namespace {
// The global line the FADT's SCI arrives on, and how it signals (kInterruptLevel and
// kInterruptActiveLow). The SCI is level-triggered and active low unless the MADT overrides its
// number: an override names the global line and may state either, and one it leaves to conform to
// the bus keeps the SCI's own, as Linux reads it. Binding the line programs the IO APIC with these
// flags, so a wrong polarity makes the idle line read as asserted, an interrupt storm nothing
// claims; QEMU's IO APIC ignores polarity and cannot show one.
uint32_t sciLine(uint32_t sci, uint32_t &flags) {
  flags = kInterruptLevel | kInterruptActiveLow;
  auto line = sci;
  for (const auto &entry : firmware::madtEntries()) {
    if ((entry.kind != firmware::MadtEntry::Kind::kInterruptOverride) ||
        (entry.interruptOverride.source != sci)) {
      continue;
    }

    const auto &redirect = entry.interruptOverride;
    line = redirect.globalIrq;
    if (redirect.polarityStated && !redirect.activeLow) {
      flags &= ~kInterruptActiveLow;
    }
    if (redirect.triggerStated && !redirect.level) {
      flags &= ~kInterruptLevel;
    }
  }
  return line;
}
} // namespace

// Builds the device table for user space from what the firmware provided: the scanout the loader
// left running, and the ACPI service, which owns the namespace and publishes everything in it. The
// builder uses the kernel heap, which is why this is here rather than in startup().
void buildDeviceTable() {
  DeviceTableBuilder builder;

  // The Acpi service's device entry. It is matched, bound and given its authority like any device,
  // and carries what the service cannot discover itself: the page holding the root pointer (so the
  // Device Manager creates the mapping), the interrupt line the firmware raises its events on (so
  // the Device Manager grants that too, and the service needs no right to claim one), and as a
  // second window the firmware variables the loader copied, which the service passes to drivers.
  //
  // Absent when there is no root pointer, in which case there are no devices at all, since
  // everything else comes from the namespace.
  const auto &tables = firmware::readTables();
  if (Boot.acpiRsdp && tables.valid) {
    DeviceTableEntry acpi;
    acpi.name = "firmware-acpi";
    acpi.identifier("firmware:acpi");
    acpi.reg(Boot.acpiRsdp, firmware::kRootPointerSize);
    if (hasFirmwareVariables()) {
      acpi.reg(Boot.firmwareVariablesBase, Boot.firmwareVariablesSize);
    }
    if (tables.hasSciInterrupt) {
      uint32_t flags = 0;
      auto line = sciLine(tables.sciInterrupt, flags);
      acpi.interrupt(line, flags);
    }

    builder.add(acpi);
  } else {
    DbgPrintf("No ACPI root pointer; no ACPI namespace");
  }

  if (Boot.framebufferBase && Boot.framebuffer.valid(Boot.framebufferSize)) {
    DeviceTableEntry display;
    display.name = "firmware-framebuffer";
    display.identifier("firmware:framebuffer");
    display.reg(Boot.framebufferBase, Boot.framebufferSize);
    display.framebuffer = Boot.framebuffer;
    builder.add(display);
    DbgPrintf("Firmware framebuffer: %ux%u, stride %u at %llx", Boot.framebuffer.width,
              Boot.framebuffer.height, Boot.framebuffer.stride,
              static_cast<unsigned long long>(Boot.framebufferBase));
  }

  // The disk images the loader placed in memory, each a block device drivers/ramdisk serves from
  // the pages the one register window names.
  for (uint32_t i = 0; i < Boot.ramDiskCount; ++i) {
    DeviceTableEntry disk;
    disk.name = "ramdisk";
    disk.name += static_cast<char>('0' + i);
    disk.identifier("firmware:ramdisk");
    disk.reg(Boot.ramDisks[i].start, Boot.ramDisks[i].size);
    builder.add(disk);
  }

  if (!builder.build()) {
    DbgPrintf("No device table; no drivers will start");
  }
}

int initializationThread(void *context) {
  loadBootArchive();

  printf("Desktop Operating System " DESKTOP_VERSION " is starting...\n");

  // Start the other processors from the MADT. The tables read here also give buildDeviceTable below
  // the firmware's event interrupt.
  initializeProcessors();

  // Once every processor has given its kind and capacity.
  initializePlacement();

  // Before the first user process, so no device a program drives reaches memory untranslated. See
  // kernel/iommu.md.
  amdvi::start();

  buildDeviceTable();

#ifdef DBG
  firmware::madtSelfTest();
  firmware::phatSelfTest();
  interruptSelfTest();
  randomSelfTest();
  wakeupPreemptionSelfTest();
  fairSchedulingSelfTest();
  prioritySelfTest();
  placementSelfTest();
#endif

  // Before the watchdog, whose reset this reports among the others, and before user space, which
  // could reach the clock's ports while the panic record is read and written.
  chipset::reportLastReset();
  panicrecord::report();
  if (hasPanicText()) {
    if (PanicTextTaken) {
      printf("Panic text: the last boot's log came from the firmware variables its panic wrote: "
             "%llu bytes.\n",
             static_cast<unsigned long long>(Boot.panicTextSize));
    } else {
      printf("Panic text: the last boot's panic wrote %llu bytes to firmware variables, and "
             "memory kept the whole log.\n",
             static_cast<unsigned long long>(Boot.panicTextSize));
    }
  }
  if (withholdRuntimeServices()) {
    panicvariables::prepare(Boot.runtimeServices);
  }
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
  }

  return 0;
}

// Gathers what the kernel's layout is drawn from (kernel/layout.md): the loader's EFI_RNG_PROTOCOL
// seed, RDSEED or RDRAND, and the time stamp counter. The BootInfo is read where boot.S maps the
// first gigabyte, as startup reads it; the command line is read first for aslr=0. A block from
// another loader is not read: startup refuses it.
uintptr_t placeKernel(uintptr_t bootInfoPhysical) {
  LayoutEntropy entropy;
  auto randomize = true;

  auto info = reinterpret_cast<const BootInfo *>(kLinkMappingBase + bootInfoPhysical);
  if ((info->magic == kBootInfoMagic) && (info->version == kBootInfoVersion)) {
    randomize = commandLineNumber(info->commandLine, sizeof(info->commandLine), "aslr", 1) != 0;

    // The generator mixes the same seed in once it exists, keyed differently.
    if ((info->size >= offsetof(BootInfo, randomSeed) + sizeof(info->randomSeed)) &&
        !info->randomSeedStatus && (info->randomSeedSize == sizeof(info->randomSeed))) {
      entropy.add(info->randomSeed, sizeof(info->randomSeed), kLayoutFromFirmware);
    }
  }

  for (unsigned word = 0; word < 4; ++word) {
    uint64_t value;
    if (processorRandom(value)) {
      entropy.addWord(value, kLayoutFromProcessor);
    }
  }

  entropy.addWord(__builtin_ia32_rdtsc(), kLayoutFromCounter);
  return layoutKernel(entropy, randomize);
}

void startup(const BootInfo *bootInfo) {
  initializeExceptionHandling();
  initializeDebugging();

  if (bootInfo->magic != kBootInfoMagic || bootInfo->version != kBootInfoVersion) {
    panic("Desktop must be loaded by the boot loader that was built with it");
  }

  // Copied first, since everything below reserves memory or hands it to the allocator, and the
  // block itself lives in that memory.
  memcpy(&Boot, bootInfo, std::min(sizeof(Boot), static_cast<size_t>(bootInfo->size)));
  if (Boot.ramDiskCount > kBootInfoMaxRamDisks) {
    panic("The boot loader described more RAM disks than there is room for");
  }
  if (Boot.size >= offsetof(BootInfo, randomSeed) + sizeof(Boot.randomSeed)) {
    clearRandomSeed(const_cast<uint8_t *>(bootInfo->randomSeed));
  }
  setCommandLine(Boot.commandLine, sizeof(Boot.commandLine));

  // Set up the framebuffer console before anything that can fail. A real PC has no debug port, so
  // until this runs the kernel cannot report anything, and the most likely report is why it stopped
  // before a display driver started.
  physaddr_t framebuffer = 0;
  uint64_t extent = 0;
  FramebufferLayout layout{};
  if (bootFramebuffer(framebuffer, extent, layout)) {
    consoleInitialize(archMapBootAperture(framebuffer, extent), layout);
  }

  reportKernelLayout();
  describeMemory();
  markKernelPages();
  markBootArchivePages();
  markRamDiskPages();
  if (hasFirmwareVariables()) {
    markDevicePages(Boot.firmwareVariablesBase, Boot.firmwareVariablesSize);
  }
  markKeptLogPages();
  markLoaderPages();
  initializeMemory();

  initializeKernel();

  // As soon as the heap can hold the last boot's text, so as little as possible of this boot's
  // early output is written where a reset loses it. Read through the direct map, which covers the
  // pages because the loader allocated them from usable memory.
  if (hasKeptLog() || hasPanicText()) {
    PanicTextTaken = debugKeepLog(
        hasKeptLog() ? physicalAddressToVirtual(Boot.keptLogBase) : nullptr,
        hasKeptLog() ? Boot.keptLogSize : 0,
        hasPanicText() ? static_cast<const char *>(physicalAddressToVirtual(Boot.panicTextBase))
                       : nullptr,
        hasPanicText() ? Boot.panicTextSize : 0);
  }
  initializeRandom();
  addFirmwareSeed();
  seedStackGuard();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
