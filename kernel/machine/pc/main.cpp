/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <kernel/interrupt.h>

char **__environ;

namespace desktop::kernel::boot {

struct MultibootHeader {
  multiboot_uint32_t magic;
  multiboot_uint32_t architecture;
  multiboot_uint32_t size;
  multiboot_uint32_t checksum;

  struct {
    multiboot_uint16_t type;
    multiboot_uint16_t flags;
    multiboot_uint32_t size;
    multiboot_uint32_t tagTypes[6];
  } information;

  struct {
    multiboot_uint16_t type;
    multiboot_uint16_t flags;
    multiboot_uint32_t size;
  } end;
} Packed(4);

static const multiboot_tag *Multiboot;
static size_t MultibootSize;

static const MultibootHeader kMultibootHeader Section(".multiboot", MULTIBOOT_HEADER_ALIGN) Used = {
    .magic = MULTIBOOT2_HEADER_MAGIC,
    .architecture = MULTIBOOT_ARCHITECTURE_I386,
    .size = sizeof(kMultibootHeader),
    .checksum = -static_cast<multiboot_uint32_t>(MULTIBOOT2_HEADER_MAGIC +
                                                 MULTIBOOT_ARCHITECTURE_I386 +
                                                 sizeof(kMultibootHeader)),

    .information = {.type = MULTIBOOT_HEADER_TAG_INFORMATION_REQUEST,
                    .size = sizeof(MultibootHeader::information),
                    .tagTypes = {MULTIBOOT_TAG_TYPE_MODULE, MULTIBOOT_TAG_TYPE_BOOTDEV,
                                 MULTIBOOT_TAG_TYPE_MMAP, MULTIBOOT_TAG_TYPE_CMDLINE,
                                 MULTIBOOT_TAG_TYPE_END, 0}},

    .end = {.type = MULTIBOOT_HEADER_TAG_END, .size = sizeof(MultibootHeader::end)}};

static_assert(countof(kMultibootHeader.information.tagTypes) % 2 == 0,
              "Even number of tag types required (null is acceptable)");

static void parseMultibootMmap(const multiboot_tag_mmap *mmap);

static void markModulePages() {
  // The first tag-sized structure is a header.
  for (auto tag = Multiboot + 1; tag->type != MULTIBOOT_TAG_TYPE_END;
       tag = addPtr(tag, alignUp(tag->size, MULTIBOOT_TAG_ALIGN))) {
    if (tag->type != MULTIBOOT_TAG_TYPE_MODULE) {
      continue;
    }

    auto module = reinterpret_cast<const multiboot_tag_module *>(tag);
    DbgPrintf("Marking module '%s' at %x, size %x", module->cmdline, module->modStart,
              module->modEnd - module->modStart);
    markPageRangeInUse(module->modStart, module->modEnd - module->modStart);
  }
}

// GRUB supplies the boot archive as the sole Multiboot2 module, named by its command line.
static const multiboot_tag_module *findBootArchiveModule() {
  // The first tag-sized structure is a header.
  for (auto tag = Multiboot + 1; tag->type != MULTIBOOT_TAG_TYPE_END;
       tag = addPtr(tag, alignUp(tag->size, MULTIBOOT_TAG_ALIGN))) {
    if (tag->type != MULTIBOOT_TAG_TYPE_MODULE) {
      continue;
    }

    auto module = reinterpret_cast<const multiboot_tag_module *>(tag);
    if (!strcmp(module->cmdline, "BootArchive")) {
      return module;
    }
  }

  panic("The boot loader did not supply a boot archive");
}

// The loader process's initial thread, suspended. Holding the thread holds the process, which holds
// its address space, so this is the only reference boot has to keep.
static ThreadRef LoaderThread;

static void loadBootArchive() {
  auto module = findBootArchiveModule();
  size_t size = module->modEnd - module->modStart;
  void *address = mapIoSpace(module->modStart, size, MemoryPermissions::kRead);

  BootArchive archive(address, size);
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
  BootArchivePageset = Pageset::createPhysical(module->modStart, alignUp(size, kPageSize));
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

static void parseMultibootInfo() {
  // The first tag-sized structure is a header.
  const multiboot_tag *tag;
  for (tag = Multiboot + 1; tag->type != MULTIBOOT_TAG_TYPE_END;
       tag = addPtr(tag, alignUp(tag->size, MULTIBOOT_TAG_ALIGN))) {
    switch (tag->type) {
    case MULTIBOOT_TAG_TYPE_MMAP:
      parseMultibootMmap(reinterpret_cast<const multiboot_tag_mmap *>(tag));
      break;

    // What binaries/boot/grub/grub.cfg put after the kernel's path. Copied now rather than
    // remembered, because the structure holding it is unmapped once the modules have been read.
    case MULTIBOOT_TAG_TYPE_CMDLINE: {
      auto line = reinterpret_cast<const multiboot_tag_string *>(tag);
      setCommandLine(line->string, tag->size - sizeof(*line));
      break;
    }

    default:
      break;
    }
  }

  MultibootSize =
      reinterpret_cast<uintptr_t>(tag) + sizeof(*tag) - reinterpret_cast<uintptr_t>(Multiboot);

  // The structure itself, which GRUB placed in memory it then reported as available.
  //
  // initializationThread maps it again and reads the module list out of it long after the
  // allocator went live, so the pages have to stop being allocatable before anything can take
  // them. Nothing noticed while the free list handed out the highest page first and this
  // structure sits near the bottom of memory; a buddy allocator makes no such promise.
  markPageRangeInUse(virtualAddressToPhysical(Multiboot), MultibootSize);
}

static void parseMultibootMmap(const multiboot_tag_mmap *mmap) {
  MemoryRange ranges[kMaxMemoryRanges];
  size_t count = 0;

  for (auto entry = reinterpret_cast<const multiboot_mmap_entry *>(mmap->entries);
       entry < reinterpret_cast<const multiboot_mmap_entry *>(addPtr(mmap, mmap->size));
       entry = addPtr(entry, mmap->entrySize)) {
    if (entry->type == MULTIBOOT_MEMORY_AVAILABLE) {
      if (count == countof(ranges)) {
        panic("The memory map provided by the boot loader has more ranges than this kernel "
              "expects");
      }

      ranges[count++] = MemoryRange{entry->addr, entry->len};
    }

#ifdef DBG
    const char *type = "Unknown";
    switch (entry->type) {
    case MULTIBOOT_MEMORY_AVAILABLE:
      type = "Available";
      break;

    case MULTIBOOT_MEMORY_RESERVED:
      type = "Reserved";
      break;

    case MULTIBOOT_MEMORY_ACPI_RECLAIMABLE:
      type = "Reclaimable";
      break;

    case MULTIBOOT_MEMORY_NVS:
      type = "Non-volatile storage";
      break;

    case MULTIBOOT_MEMORY_BADRAM:
      type = "Bad";
      break;

    default:
      break;
    }

    DbgPrintf("%llx-%llx (%llu KB) %s", entry->addr, entry->addr + entry->len, entry->len / 0x400,
              type);
#endif
  }

  // Everything the map did not call available is simply not in a region, so there is nothing left
  // to say about it.
  initializePageDatabase(ranges, count);
}

// What the machine has, out of the namespace the firmware describes it with, written where user
// space can read it. The builder collects on the kernel heap, which is why this is here and not in
// startup().
void buildDeviceTable() {
  DeviceTableBuilder builder;
  auto found = acpiDevices(builder);

  DbgPrintf("The ACPI namespace describes %llu devices", static_cast<unsigned long long>(found));
  if (!builder.build()) {
    DbgPrintf("This machine boots without a device table, and so without drivers");
  }
}

int initializationThread(void *context) {
  // After switching to the new page tables, the existing multiboot mapping may no longer be
  // valid.
  Multiboot = reinterpret_cast<multiboot_tag *>(
      mapIoSpace(virtualAddressToPhysical(Multiboot), MultibootSize, MemoryPermissions::kRead));

  loadBootArchive();

  // Unmap the multiboot structure. The boot loader may have placed this structure within an
  // already in-use page, so it is not safe to free the physical pages.
  unmapIoSpace(const_cast<multiboot_tag *>(Multiboot));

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

void startup(multiboot_uint32_t magic, const multiboot_tag *multiboot) {
  Multiboot = multiboot;

  initializeExceptionHandling();
  initializeDebugging();

  DbgPrintf("magic=%x, multiboot=%p", magic, multiboot);
  if (magic != 0x36d76289) {
    panic("Desktop must be loaded by a Multiboot2-compliant boot loader");
  }

  parseMultibootInfo();
  markKernelPages();
  markModulePages();
  initializeMemory();

  initializeKernel();

  // The process manager starts the system initialization thread and does not return.
  initializeProcessManager();
}
} // namespace desktop::kernel::boot
