/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting the kernel on a PC
 *   Desktop Boot Loader
 **********************************************************/
#include "loader.h"
#include <desktop/firmware_variables.h>
#include <machine/boot_info.h>
#include <stddef.h>

// The kernel is an ELF image linked to run at one physical address, and is told about the machine
// in a BootInfo, which <machine/boot_info.h> defines for both. See kernel/boot.md.
namespace desktop::efi {
namespace {

using kernel::boot::BootInfo;
using kernel::boot::BootRange;
using kernel::boot::kApTrampolineBase;
using kernel::boot::kApTrampolinePages;
using kernel::boot::kBootInfoMagic;
using kernel::boot::kBootInfoMaxRanges;
using kernel::boot::kBootInfoMaxRuntimeRanges;
using kernel::boot::kBootInfoVersion;

// The kernel reads its BootInfo as `physical | 0xffffffff80000000` through the boot page tables,
// whose only identity entry is one 1 GB large page. A block above this faults on the kernel's
// first access to it. See kernel/arch/x86_64/boot_tables.cpp.
constexpr uint64_t kBootInfoAddressLimit = 0x40000000;

// QEMU's debug console, where the kernel's own output goes (see kernel/machine/pc/debugcon.cpp).
// Writing to it is harmless on machines without the port, so it remains usable after boot services
// and ConOut are gone.
constexpr uint16_t kDebugPort = 0xe9;

struct Elf64Header {
  uint8_t identity[16];
  uint16_t type;
  uint16_t machine;
  uint32_t version;
  uint64_t entry;
  uint64_t programHeaderOffset;
  uint64_t sectionHeaderOffset;
  uint32_t flags;
  uint16_t headerSize;
  uint16_t programHeaderSize;
  uint16_t programHeaderCount;
  uint16_t sectionHeaderSize;
  uint16_t sectionHeaderCount;
  uint16_t sectionNameIndex;
};

struct Elf64ProgramHeader {
  uint32_t type;
  uint32_t flags;
  uint64_t offset;
  uint64_t virtualAddress;
  uint64_t physicalAddress;
  uint64_t fileSize;
  uint64_t memorySize;
  uint64_t alignment;
};

constexpr uint32_t kProgramTypeLoad = 1;
constexpr uint32_t kProgramFlagExecute = 1;

// The kernel entry point, called with the System V ABI and a pointer to the BootInfo.
typedef void(__attribute__((sysv_abi)) * KernelEntry)(const BootInfo *);

// What the parts below fill in, and the kernel's entry point.
BootInfo *Info;
uint64_t KernelEntryPoint;

// Reports what the firmware says owns a range it refused to allocate. The kernel is linked non-PIC
// at physical_load_addr, so the only fix is to relink it elsewhere, and the memory map is the only
// way to decide where (or to see whether the conflict is something other than a reserved region).
// Boot services are still available, so this can still allocate and fail() can still reach the
// screen.
void describeConflict(uint64_t start, uint64_t size) {
  uint64_t mapSize = 0;
  uint64_t mapKey = 0;
  uint64_t descriptorSize = 0;
  uint32_t descriptorVersion = 0;
  if (Boot->getMemoryMap(&mapSize, nullptr, &mapKey, &descriptorSize, &descriptorVersion) !=
      kBufferTooSmall) {
    return;
  }

  mapSize += 16 * descriptorSize + kPageSize;
  uint8_t *map = nullptr;
  if (Boot->allocatePool(MemoryType::kLoaderData, mapSize, reinterpret_cast<void **>(&map)) !=
      kSuccess) {
    return;
  }

  if (Boot->getMemoryMap(&mapSize, reinterpret_cast<MemoryDescriptor *>(map), &mapKey,
                         &descriptorSize, &descriptorVersion) == kSuccess) {
    for (uint64_t at = 0; at < mapSize; at += descriptorSize) {
      const auto *descriptor = reinterpret_cast<const MemoryDescriptor *>(map + at);
      auto end = descriptor->physicalStart + descriptor->pageCount * kPageSize;
      if ((descriptor->physicalStart < start + size) && (end > start)) {
        debugHex("boot: conflicting range at", descriptor->physicalStart);
        debugHex("boot: conflicting pages", descriptor->pageCount);
        debugHex("boot: conflicting type", static_cast<uint64_t>(descriptor->type));
      }
    }
  }

  Boot->freePool(map);
}

// Places the segments, and returns the entry point's physical address.
uint64_t loadKernel(const uint8_t *image) {
  const auto *header = reinterpret_cast<const Elf64Header *>(image);
  if (header->identity[0] != 0x7f || header->identity[1] != 'E' || header->identity[2] != 'L' ||
      header->identity[3] != 'F') {
    fail(u"the kernel on the boot volume is not an ELF image", "boot: bad ELF magic");
  }

  const auto *headers =
      reinterpret_cast<const Elf64ProgramHeader *>(image + header->programHeaderOffset);

  uint64_t lowest = ~uint64_t{0};
  uint64_t highest = 0;
  for (unsigned i = 0; i < header->programHeaderCount; ++i) {
    const auto &segment = headers[i];
    if (segment.type != kProgramTypeLoad || !segment.memorySize) {
      continue;
    }

    if (segment.physicalAddress < lowest) {
      lowest = segment.physicalAddress;
    }

    if (segment.physicalAddress + segment.memorySize > highest) {
      highest = segment.physicalAddress + segment.memorySize;
    }
  }

  if (lowest >= highest) {
    fail(u"the kernel on the boot volume has nothing to load", "boot: no PT_LOAD segments");
  }

  // One allocation per segment, with a memory type matching its purpose. Firmware implementing the
  // UEFI memory protection policy makes data non-executable and code read-only, so putting the
  // whole kernel in one type would fault immediately: it executes .text while writing page tables
  // in .bss.
  //
  // This requires page-aligned segments that do not share a page; if a linker script change breaks
  // that, the overlap is refused below rather than mistyped.
  PhysicalAddress base = lowest & ~(kPageSize - 1);
  auto pages = pagesFor(highest - base);
  PhysicalAddress allocated = base;

  recordHex("kernel.base", base);
  recordHex("kernel.pages", pages);

  for (unsigned i = 0; i < header->programHeaderCount; ++i) {
    const auto &segment = headers[i];
    if (segment.type != kProgramTypeLoad || !segment.memorySize) {
      continue;
    }

    auto start = segment.physicalAddress & ~(kPageSize - 1);
    auto end = pagesFor(segment.physicalAddress + segment.memorySize) * kPageSize;
    if (start < allocated) {
      debugHex("boot: segment overlaps the one before it at", start);
      fail(u"this kernel's segments share a page, which the loader cannot type separately",
           "boot: overlapping PT_LOAD segments");
    }

    PhysicalAddress at = start;
    auto type =
        (segment.flags & kProgramFlagExecute) ? MemoryType::kLoaderCode : MemoryType::kLoaderData;
    if (Boot->allocatePages(AllocateType::kAddress, type, (end - start) / kPageSize, &at) !=
        kSuccess) {
      debugHex("boot: wanted kernel segment at", start);
      describeConflict(start, end - start);
      fail(u"the firmware is using the memory this kernel is linked to run in",
           "boot: AllocatePages(AllocateAddress) failed for a kernel segment");
    }

    recordHex((segment.flags & kProgramFlagExecute) ? "segment.code" : "segment.data", start);
    recordHex("  pages", (end - start) / kPageSize);
    allocated = end;
  }

  for (unsigned i = 0; i < header->programHeaderCount; ++i) {
    const auto &segment = headers[i];
    if (segment.type != kProgramTypeLoad || !segment.fileSize) {
      continue;
    }

    auto *to = reinterpret_cast<uint8_t *>(segment.physicalAddress);
    const auto *from = image + segment.offset;
    for (uint64_t at = 0; at < segment.fileSize; ++at) {
      to[at] = from[at];
    }
  }

  // The entry point is a virtual address; find its physical address from the segment containing it.
  for (unsigned i = 0; i < header->programHeaderCount; ++i) {
    const auto &segment = headers[i];
    if (segment.type == kProgramTypeLoad && header->entry >= segment.virtualAddress &&
        header->entry < segment.virtualAddress + segment.memorySize) {
      return header->entry - segment.virtualAddress + segment.physicalAddress;
    }
  }

  fail(u"the kernel on the boot volume has an entry point outside it",
       "boot: e_entry is in no PT_LOAD");
}

void readAcpiPointer(BootInfo *info) {
  for (uint64_t i = 0; i < System->configurationTableEntries; ++i) {
    const auto &entry = System->configurationTable[i];
    if (entry.vendorGuid == kAcpi20Table) {
      info->acpiRsdp = reinterpret_cast<uint64_t>(entry.vendorTable);
      return;
    }

    if (entry.vendorGuid == kAcpi10Table && !info->acpiRsdp) {
      info->acpiRsdp = reinterpret_cast<uint64_t>(entry.vendorTable);
    }
  }
}

// The kept log's address, remembered in a variable so the next boot can ask for the same pages. A
// variable rather than a fixed address, because what is free depends on the machine.
constexpr const char16_t *kKeptLogVariable = u"DesktopKeptLog";

struct KeptLogVariable {
  uint64_t base;
  uint64_t size;
};

// Where a new kept log may start. Firmware allocates from the top of memory down, and decompresses
// and runs its early phases in the low tens of megabytes, so the lowest free memory above this is
// what the firmware is least likely to write during the next boot's startup.
constexpr uint64_t kKeptLogFloor = 64 * 1024 * 1024;
constexpr uint64_t kKeptLogAlignment = 1024 * 1024;

// The lowest address at or above kKeptLogFloor where the kept log fits in conventional memory, or
// zero if there is none.
PhysicalAddress lowestKeptLogRange(uint64_t pages) {
  uint64_t mapSize = 0;
  uint64_t mapKey = 0;
  uint64_t descriptorSize = 0;
  uint32_t descriptorVersion = 0;
  if (Boot->getMemoryMap(&mapSize, nullptr, &mapKey, &descriptorSize, &descriptorVersion) !=
      kBufferTooSmall) {
    return 0;
  }

  mapSize += 16 * descriptorSize + kPageSize;
  uint8_t *map = nullptr;
  if (Boot->allocatePool(MemoryType::kLoaderData, mapSize, reinterpret_cast<void **>(&map)) !=
      kSuccess) {
    return 0;
  }

  PhysicalAddress lowest = 0;
  if (Boot->getMemoryMap(&mapSize, reinterpret_cast<MemoryDescriptor *>(map), &mapKey,
                         &descriptorSize, &descriptorVersion) == kSuccess) {
    for (uint64_t at = 0; at < mapSize; at += descriptorSize) {
      const auto *descriptor = reinterpret_cast<const MemoryDescriptor *>(map + at);
      if (descriptor->type != MemoryType::kConventional) {
        continue;
      }

      auto end = descriptor->physicalStart + descriptor->pageCount * kPageSize;
      auto start =
          descriptor->physicalStart < kKeptLogFloor ? kKeptLogFloor : descriptor->physicalStart;
      start = (start + kKeptLogAlignment - 1) & ~(kKeptLogAlignment - 1);
      if ((start < end) && (end - start >= pages * kPageSize) && (!lowest || start < lowest)) {
        lowest = start;
      }
    }
  }

  Boot->freePool(map);
  return lowest;
}

// Reserves the kept log's pages: the ones the last boot used if the firmware will give them again,
// since they hold its text, and otherwise new ones, remembered for next time. A machine that
// refuses both boots without one.
void reserveKeptLog(BootInfo *info) {
  using kernel::boot::kKeptLogSize;
  auto pages = pagesFor(kKeptLogSize);
  auto *runtime = System->runtimeServices;

  KeptLogVariable remembered{};
  uint64_t size = sizeof(remembered);
  uint32_t attributes = 0;
  if (runtime &&
      runtime->getVariable(kKeptLogVariable, &kDesktopVariables, &attributes, &size, &remembered) ==
          kSuccess &&
      size == sizeof(remembered) && remembered.size == kKeptLogSize) {
    PhysicalAddress at = remembered.base;
    if (Boot->allocatePages(AllocateType::kAddress, MemoryType::kLoaderData, pages, &at) ==
        kSuccess) {
      info->keptLogBase = at;
      info->keptLogSize = kKeptLogSize;
      recordHex("keptlog.base", at);
      return;
    }

    recordHex("keptlog.unavailable", remembered.base);
  }

  PhysicalAddress at = lowestKeptLogRange(pages);
  if (!at || Boot->allocatePages(AllocateType::kAddress, MemoryType::kLoaderData, pages, &at) !=
                 kSuccess) {
    at = 0;
    if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pages, &at) !=
        kSuccess) {
      record("keptlog: no memory\r\n");
      debug("boot: no memory for the kept log");
      return;
    }
  }

  info->keptLogBase = at;
  info->keptLogSize = kKeptLogSize;
  recordHex("keptlog.new", at);

  // Written only when the address changes, so a machine that keeps finding the same pages never
  // writes its variable store again.
  KeptLogVariable chosen{at, kKeptLogSize};
  auto status = runtime ? runtime->setVariable(kKeptLogVariable, &kDesktopVariables,
                                               kVariableNonVolatile | kVariableBootServiceAccess,
                                               sizeof(chosen), &chosen)
                        : kUnsupported;
  if (status != kSuccess) {
    recordHex("keptlog.variable", status);
  }
}

// Reads the text the last boot's panic wrote into firmware variables, oldest byte first, into pages
// of its own for the kernel (kernel/watchdog.md#the-panics-text), and deletes the variables, so
// each panic's text is read once and the store does not fill. Also passes the kernel the runtime
// services table that a panic writes them through.
void readPanicText(BootInfo *info) {
  using kernel::boot::kPanicChunkBytes;
  using kernel::boot::kPanicChunks;

  auto *runtime = System->runtimeServices;
  info->runtimeServices = reinterpret_cast<uint64_t>(runtime);
  if (!runtime) {
    return;
  }

  // Chunk 00 is the newest, and only an unbroken run from it is the last panic's.
  static uint8_t chunks[kPanicChunks][kPanicChunkBytes];
  static uint64_t lengths[kPanicChunks];
  unsigned found = 0;
  uint64_t total = 0;
  for (unsigned index = 0; index < kPanicChunks; ++index) {
    char16_t name[] = u"DesktopPanic00";
    name[12] = static_cast<char16_t>(u'0' + index / 10);
    name[13] = static_cast<char16_t>(u'0' + index % 10);

    uint64_t size = kPanicChunkBytes;
    uint32_t attributes = 0;
    auto status = runtime->getVariable(name, &kDesktopVariables, &attributes, &size, chunks[index]);
    if (status == kNotFound) {
      continue;
    }

    if ((status == kSuccess) && (found == index) && (attributes & kVariableRuntimeAccess)) {
      lengths[index] = size;
      total += size;
      found = index + 1;
    } else {
      recordHex("panictext.status", status);
    }

    runtime->setVariable(name, &kDesktopVariables, 0, 0, nullptr);
  }

  if (!found) {
    return;
  }
  recordHex("panictext.bytes", total);

  PhysicalAddress at = 0;
  if ((info->reservedCount == kBootInfoMaxRanges) ||
      (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pagesFor(total),
                           &at) != kSuccess)) {
    record("panictext: no memory\r\n");
    return;
  }

  auto *into = reinterpret_cast<uint8_t *>(at);
  for (auto index = found; index-- > 0;) {
    for (uint64_t byte = 0; byte < lengths[index]; ++byte) {
      *into++ = chunks[index][byte];
    }
  }

  info->panicTextBase = at;
  info->panicTextSize = total;
  info->reserved[info->reservedCount++] = BootRange{at, pagesFor(total) * kPageSize};
}

// The vendors whose variables drivers read: Intel's connectivity variables for Wi-Fi (the SAR,
// geographic and regulatory tables), those common to Wi-Fi and Bluetooth, and Bluetooth's; and
// Cirrus Logic's, whose CirrusSmartAmpCalibrationData holds the factory calibration of a laptop's
// speaker amplifiers.
constexpr Guid kPassedVendors[] = {
    {0x92daaf2f, 0xc02b, 0x455b, {0xb2, 0xec, 0xf5, 0xa3, 0x59, 0x4f, 0x4a, 0xea}},
    {0xe65d8884, 0xd4af, 0x4b20, {0x8d, 0x03, 0x77, 0x2e, 0xcc, 0x3d, 0xa5, 0x31}},
    {0x42780dd5, 0x9a7d, 0x404c, {0x80, 0xe4, 0x7f, 0x70, 0x94, 0x36, 0x03, 0x94}},
    {0x02f9af02, 0x7734, 0x4233, {0xb4, 0x3d, 0x93, 0xfe, 0x5a, 0xa3, 0x5d, 0xb3}},
};

// The most the loader passes on, and of one value. Intel's are tens to hundreds of bytes each, and
// Cirrus Logic's calibration on the XPS 13 is 168.
constexpr uint64_t kPassedBytes = 32 * 1024;
constexpr uint64_t kPassedValueBytes = 4096;

// Copies the variables of kPassedVendors into pages of their own for the kernel to publish, in the
// layout firmware_variables.h gives (services/acpi/acpi.md#firmware-variables). The kernel calls no
// runtime service but to record a panic, so drivers can read only what is copied here. A name that
// is not printable ASCII, or a value larger than kPassedValueBytes, is skipped; a name longer than
// the buffer ends the walk, since the next name is found from the last.
void readFirmwareVariables(BootInfo *info) {
  auto *runtime = System->runtimeServices;
  if (!runtime) {
    return;
  }

  static uint8_t staged[kPassedBytes];
  static char16_t name[256];
  static uint8_t value[kPassedValueBytes];
  auto &header = *reinterpret_cast<FirmwareVariablesHeader *>(staged);
  header = {kFirmwareVariablesMagic, 0, sizeof(FirmwareVariablesHeader)};

  name[0] = 0;
  Guid vendor{};
  for (;;) {
    uint64_t nameSize = sizeof(name);
    auto status = runtime->getNextVariableName(&nameSize, name, &vendor);
    if (status == kNotFound) {
      break;
    }
    if (status != kSuccess) {
      recordHex("variables.walk", status);
      break;
    }

    auto passed = false;
    for (const auto &wanted : kPassedVendors) {
      passed |= vendor == wanted;
    }
    uint16_t length = 0;
    while (length < sizeof(name) / sizeof(name[0]) && name[length] != 0) {
      passed &= name[length] >= 0x20 && name[length] < 0x7f;
      ++length;
    }
    if (!passed) {
      continue;
    }

    uint64_t size = sizeof(value);
    uint32_t attributes = 0;
    status = runtime->getVariable(name, &vendor, &attributes, &size, value);
    if (status != kSuccess) {
      recordHex("variables.read", status);
      continue;
    }

    FirmwareVariableEntry entry{};
    __builtin_memcpy(entry.vendor, &vendor, sizeof(entry.vendor));
    entry.attributes = attributes;
    entry.valueSize = static_cast<uint32_t>(size);
    entry.nameSize = length;
    auto stride = firmwareVariableStride(entry);
    if (header.size + stride > sizeof(staged)) {
      record("variables: too many\r\n");
      break;
    }

    auto *at = staged + header.size;
    __builtin_memset(at, 0, stride);
    __builtin_memcpy(at, &entry, sizeof(entry));
    for (uint16_t index = 0; index < length; ++index) {
      at[sizeof(entry) + index] = static_cast<uint8_t>(name[index]);
    }
    __builtin_memcpy(at + sizeof(entry) + length, value, size);
    header.size += stride;
    ++header.count;
  }

  if (!header.count) {
    return;
  }
  recordHex("variables.count", header.count);

  PhysicalAddress at = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pagesFor(header.size),
                          &at) != kSuccess) {
    record("variables: no memory\r\n");
    return;
  }
  __builtin_memcpy(reinterpret_cast<void *>(at), staged, header.size);
  info->firmwareVariablesBase = at;
  info->firmwareVariablesSize = header.size;
}

// The firmware's runtime services, which a panic calls (kernel/watchdog.md#the-panics-text).
bool runtime(MemoryType type) {
  return (type == MemoryType::kRuntimeServicesCode) || (type == MemoryType::kRuntimeServicesData);
}

void describeMemory(BootInfo *info, const MemoryMap &map) {
  Runs<BootRange> ranges(info->ranges, kBootInfoMaxRanges);
  auto scanoutStart = info->framebufferBase & ~(kPageSize - 1);
  auto scanoutEnd =
      (info->framebufferBase + info->framebufferSize + kPageSize - 1) & ~(kPageSize - 1);

  ascending(map, usable, [&](uint64_t start, uint64_t end) {
    if (info->framebufferBase && start < scanoutEnd && end > scanoutStart) {
      ranges.append(start, scanoutStart > start ? scanoutStart : start);
      ranges.append(scanoutEnd < end ? scanoutEnd : end, end);
    } else {
      ranges.append(start, end);
    }
  });

  if (ranges.dropped()) {
    debugHex("boot: memory ranges dropped", ranges.dropped());
    debugHex("boot: bytes dropped", ranges.droppedBytes());
  }

  info->rangeCount = ranges.count();
  if (!info->rangeCount) {
    fail(u"the firmware describes no usable memory", "boot: empty memory map");
  }
}

// Lists the runtime services' memory for the kernel, which refuses physical pagesets over it: the
// kernel calls GetVariable and SetVariable with every address mapped, so a program that could
// change that code, or the table that leads to it, could have the kernel run its own. It calls them
// only when the list is whole and holds all three. Runs after ExitBootServices, like
// describeMemory, and reads the table where the firmware left it, since the kernel never calls
// SetVirtualAddressMap.
void describeRuntime(BootInfo *info, const MemoryMap &map) {
  bool whole = true;
  ascending(map, runtime, [&](uint64_t start, uint64_t end) {
    if (info->runtimeRangeCount) {
      auto &last = info->runtimeRanges[info->runtimeRangeCount - 1];
      if (last.start + last.size == start) {
        last.size += end - start;
        return;
      }
    }

    if (info->runtimeRangeCount == kBootInfoMaxRuntimeRanges) {
      whole = false;
      return;
    }

    info->runtimeRanges[info->runtimeRangeCount++] = BootRange{start, end - start};
  });

  auto listed = [&](uint64_t address, uint64_t size) {
    for (uint32_t i = 0; i < info->runtimeRangeCount; ++i) {
      const auto &range = info->runtimeRanges[i];
      if ((address >= range.start) && (size <= range.size) &&
          (address - range.start <= range.size - size)) {
        return true;
      }
    }
    return false;
  };

  const auto *table = reinterpret_cast<const RuntimeServices *>(info->runtimeServices);
  info->runtimeContained = table && whole &&
                           listed(info->runtimeServices, sizeof(RuntimeServices)) &&
                           listed(reinterpret_cast<uint64_t>(table->getVariable), 1) &&
                           listed(reinterpret_cast<uint64_t>(table->setVariable), 1);
  if (table && !info->runtimeContained) {
    debug("boot: the runtime services are not all in their own memory, so the kernel calls none");
  }
}

} // namespace

const char16_t *const kLoaderName = u"BOOTX64.EFI";

void machineDebugPut(char c) {
  asm volatile("outb %0, %1" : : "a"(static_cast<uint8_t>(c)), "Nd"(kDebugPort));
}

void machineHalt() {
  for (;;) {
    asm volatile("cli; hlt");
  }
}

// String instructions rather than the byte loops of memcpy and memset, for the boot archive and the
// RAM disks, which are megabytes.
void copyBytes(void *to, const void *from, uint64_t size) {
  asm volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(size) : : "memory");
}

void fillZero(void *to, uint64_t size) {
  asm volatile("rep stosb" : "+D"(to), "+c"(size) : "a"(0) : "memory");
}

void machinePrepare() {
  // Allocated first because the address is fixed: the kernel starts application processors on a
  // trampoline that must be where startup.S was assembled to run. Allocating it as loader data
  // makes it appear in the memory map as usable, so boot can reserve it from the page database.
  // QEMU describes low memory as conventional so this always succeeds there; real firmware might
  // not.
  PhysicalAddress trampoline = kApTrampolineBase;
  if (Boot->allocatePages(AllocateType::kAddress, MemoryType::kLoaderData, kApTrampolinePages,
                          &trampoline) != kSuccess) {
    debugHex("boot: wanted the trampoline at", kApTrampolineBase);
    fail(u"the firmware is using the low memory this kernel starts its processors from",
         "boot: AllocatePages(AllocateAddress) failed for the AP trampoline");
  }

  // Not listed in BootInfo::reserved: the pages must be in the database before they can be
  // reserved, and archReserveBootPages does that before publishFreePages, so nothing can take them
  // first.

  PhysicalAddress infoAddress = kBootInfoAddressLimit - 1;
  if (Boot->allocatePages(AllocateType::kMaxAddress, MemoryType::kLoaderData,
                          pagesFor(sizeof(BootInfo)), &infoAddress) != kSuccess) {
    fail(u"cannot allocate the boot information block", "boot: AllocatePages failed for BootInfo");
  }

  auto *info = reinterpret_cast<BootInfo *>(infoAddress);
  fillZero(info, sizeof(BootInfo));
  Info = info;

  info->magic = kBootInfoMagic;
  info->version = kBootInfoVersion;
  info->size = sizeof(BootInfo);
  info->reserved[info->reservedCount++] =
      BootRange{infoAddress, pagesFor(sizeof(BootInfo)) * kPageSize};

  // Before anything else allocates, so the pages the last boot wrote its log into are still free to
  // ask for.
  reserveKeptLog(info);
  readPanicText(info);
  readFirmwareVariables(info);
}

void machineLoadKernel(const uint8_t *image, uint64_t) {
  KernelEntryPoint = loadKernel(image);
  debugHex("boot: kernel entry", KernelEntryPoint);
}

void machinePlaceArchive(void *contents, uint64_t size) {
  PhysicalAddress archive = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pagesFor(size),
                          &archive) != kSuccess) {
    fail(u"cannot allocate room for the boot archive",
         "boot: AllocatePages failed for the boot archive");
  }

  Info->archiveBase = archive;
  Info->archiveSize = size;
  copyBytes(reinterpret_cast<void *>(archive), contents, size);
  Boot->freePool(contents);
  debugHex("boot: boot archive", archive);
}

// Page aligned, because the kernel hands the pages to drivers/ramdisk as they are.
void machinePlaceRamDisk(const RamDiskFile &file) {
  PhysicalAddress disk = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData,
                          pagesFor(file.diskBytes), &disk) != kSuccess) {
    debugHex("boot: RAM disk size", file.diskBytes);
    fail(u"there is not enough memory for a RAM disk", "boot: AllocatePages failed for a RAM disk");
  }

  auto *at = reinterpret_cast<uint8_t *>(disk);
  copyBytes(at, file.contents, file.imageBytes);
  fillZero(at + file.imageBytes, file.diskBytes - file.imageBytes);
  Boot->freePool(file.contents);

  Info->ramDisks[Info->ramDiskCount++] = BootRange{disk, file.diskBytes};
  recordHex("ramdisk.base", disk);
  recordHex("ramdisk.size", file.diskBytes);
  debugHex("boot: RAM disk", disk);
}

void machineDescribe(const Handoff &handoff) {
  auto *info = Info;
  info->framebufferBase = handoff.framebufferBase;
  info->framebufferSize = handoff.framebufferSize;
  info->framebuffer = handoff.framebuffer;

  static_assert(sizeof(info->bootSource) == sizeof(handoff.source));
  info->bootSource = handoff.source;

  static_assert(sizeof(info->commandLine) == sizeof(handoff.commandLine));
  copyBytes(info->commandLine, handoff.commandLine, sizeof(info->commandLine));

  info->randomSeedStatus = handoff.randomSeedStatus;
  if (handoff.randomSeedStatus == kSuccess) {
    static_assert(sizeof(info->randomSeed) == sizeof(handoff.randomSeed));
    copyBytes(info->randomSeed, handoff.randomSeed, sizeof(info->randomSeed));
    info->randomSeedSize = sizeof(info->randomSeed);
  }

  readAcpiPointer(info);
  if (!info->acpiRsdp) {
    fail(u"this machine's firmware publishes no ACPI tables", "boot: no ACPI table in EFI config");
  }

  recordHex("kernel.entry", KernelEntryPoint);
  recordHex("archive.base", info->archiveBase);
  recordHex("acpi.rsdp", info->acpiRsdp);
  recordHex("bootinfo.at", reinterpret_cast<uint64_t>(info));
}

void machineEnter(const Handoff &, const MemoryMap &map) {
  // The firmware's interrupt handlers are gone whether or not it masked them.
  asm volatile("cli");
  describeMemory(Info, map);
  describeRuntime(Info, map);
  reinterpret_cast<KernelEntry>(KernelEntryPoint)(Info);
  fail(u"the kernel returned", "boot: the kernel returned");
}
} // namespace desktop::efi
