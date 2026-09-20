/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <kernel/interrupt.h>
#include <kernel/random.h>
#include <machine/firmware_tables.h>

char **__environ;

namespace desktop::kernel::boot {

// What the EFI loader left behind, copied out of the loader's page rather than read in place: the
// block is a couple of kilobytes, and the copy is what lets the pages holding it go back to the
// allocator with the rest of what the loader used.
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

// The loader's own allocations. They are in its memory map as usable, because the kernel image and
// the boot archive are among them and the page database has to know about a page before anything
// can reserve it -- so what must not be handed out is named here instead. The image and the archive
// are absent: each is marked from what describes it, the program headers and BootInfo::archiveBase,
// which is where their extents are known exactly. The application processor trampoline is absent
// for the same reason -- archReserveBootPages marks it -- though the loader does have to allocate
// it, so that these pages reach the database at all.
static void markLoaderPages() {
  for (uint32_t i = 0; i < Boot.reservedCount; ++i) {
    DbgPrintf("Marking loader allocation at %llx, size %llx",
              static_cast<unsigned long long>(Boot.reserved[i].start),
              static_cast<unsigned long long>(Boot.reserved[i].size));
    markPageRangeInUse(Boot.reserved[i].start, Boot.reserved[i].size);
  }
}

static void markBootArchivePages() { markPageRangeInUse(Boot.archiveBase, Boot.archiveSize); }

// The loader process's initial thread, suspended. Holding the thread holds the process, which holds
// its address space, so this is the only reference boot has to keep.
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

  // Build the process here rather than remembering the image: loading copies every segment into
  // the new address space, so the archive can be released below as usual. The thread comes back
  // suspended and is started once the rest of the machine is up.
  LoaderThread =
      loadInitialProcess(std::string(loader.name.data(), loader.name.size()), loader.data);

  // Unmap the kernel's own view of the archive. The pages stay where they are and stay in use: they
  // become a pageset, so that a program can read what the system booted from rather than the kernel
  // having to hand out one file at a time. It costs the archive's own size and nothing else, since
  // this is the copy the boot loader already placed rather than a second one.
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

// The ACPI root system description pointer, which the firmware published in its configuration
// table and the loader carried across. Answered here rather than searched for: AcpiFindRootPointer
// reads the BIOS data area and the read-only region below a megabyte, and UEFI firmware is not
// obliged to have left a copy in either.
physaddr_t acpiRootPointer() { return Boot.acpiRsdp; }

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

  // Everything the firmware did not describe as memory the kernel may use is simply not in a
  // range, so there is nothing left to say about it.
  initializePageDatabase(reinterpret_cast<const MemoryRange *>(Boot.ranges), Boot.rangeCount);
}

// What the machine has, out of the namespace the firmware describes it with, written where user
// space can read it. The builder collects on the kernel heap, which is why this is here and not in
// startup().
void buildDeviceTable() {
  DeviceTableBuilder builder;
  auto found = acpiDevices(builder);

  // What the Acpi service is bound to. It is a device in the sense that matters here: it is
  // matched, bound and handed its authority the way every other device is, and what it carries is
  // the two things the service cannot find out for itself. The register is the page the root
  // pointer is on, so that the Device Manager mints the mapping rather than the service going
  // looking; the interrupt is the line the firmware raises its own events on, so that the Device
  // Manager mints that too and the service needs no right to claim one.
  //
  // Absent on a machine that publishes no root pointer, which is then a machine with no devices at
  // all -- everything else in the table comes out of the namespace this reaches.
  const auto &tables = firmware::readTables();
  if (Boot.acpiRsdp && tables.valid) {
    DeviceTableEntry acpi;
    acpi.name = "firmware-acpi";
    acpi.identifier("firmware:acpi");
    acpi.reg(Boot.acpiRsdp, firmware::kRootPointerSize);
    if (tables.hasSciInterrupt) {
      acpi.interrupt(tables.sciInterrupt, kInterruptLevel | kInterruptActiveLow);
    }

    builder.add(acpi);
  } else {
    DbgPrintf("No ACPI root pointer, so nothing will own the namespace");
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

  DbgPrintf("The ACPI namespace describes %llu devices", static_cast<unsigned long long>(found));
  if (!builder.build()) {
    DbgPrintf("This machine boots without a device table, and so without drivers");
  }
}

int initializationThread(void *context) {
  loadBootArchive();

  printf("Desktop Operating System\n");
  printf("Copyright (C) Andrew Harper\n\n");

  // Both halves run here rather than in startup(), because ACPICA expects a thread to be running
  // underneath it: AcpiOsGetThreadId and AcpiOsExecute have nothing to answer with until the
  // scheduler exists.
  acpi::initialize();

  // Start additional processors. Needs the tables loaded above, for the MADT.
  initializeProcessors();

  // After the IO APICs, because \_PIC(1) tells the firmware that the APIC interrupt model is the
  // one in use, which is only true once they have been programmed.
  acpi::enable();

  // And after that, because the namespace is not loaded and _STA has not run until
  // AcpiInitializeObjects has: a walk before this reports devices the firmware would have said were
  // not there.
  buildDeviceTable();

#ifdef DBG
  interruptSelfTest();
  randomSelfTest();
#endif

  DbgPrintf("Desktop has booted");

  // Hand control to user mode.
  if (LoaderThread) {
    DbgPrintf("Starting the loader process");
    LoaderThread->start();

    // Released once it is running, because start takes a reference of its own. Holding this one
    // would keep the thread and, through it, the whole loader process alive after it exits: the
    // kernel stack, the handle table and every page of the address space, none of which boot has
    // any further use for.
    LoaderThread = nullptr;
  }

  return 0;
}

void startup(const BootInfo *bootInfo) {
  initializeExceptionHandling();
  initializeDebugging();

  if (bootInfo->magic != kBootInfoMagic || bootInfo->version != kBootInfoVersion) {
    panic("Desktop must be loaded by the boot loader that was built with it");
  }

  // Copied whole, and before anything else reads it: everything below either reserves memory or
  // hands it to the allocator, and the block itself is in the memory being handed over.
  memcpy(&Boot, bootInfo, std::min(sizeof(Boot), static_cast<size_t>(bootInfo->size)));
  if (Boot.size >= offsetof(BootInfo, randomSeed) + sizeof(Boot.randomSeed)) {
    clearRandomSeed(const_cast<uint8_t *>(bootInfo->randomSeed));
  }
  setCommandLine(Boot.commandLine, sizeof(Boot.commandLine));

  // Before anything that can fail. A real PC decodes nothing at the debug port, so until this runs
  // the kernel has no way to say anything at all -- and what it has to say most is why it stopped
  // between here and a display driver, which is a long way further on.
  physaddr_t framebuffer = 0;
  uint64_t extent = 0;
  FramebufferLayout layout{};
  if (bootFramebuffer(framebuffer, extent, layout)) {
    consoleInitialize(archMapBootAperture(framebuffer, extent), layout);
  }

  printf("Desktop starting\n");

  describeMemory();
  markKernelPages();
  markBootArchivePages();
  markLoaderPages();
  initializeMemory();

  initializeKernel();
  initializeRandom();
  addFirmwareSeed();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
