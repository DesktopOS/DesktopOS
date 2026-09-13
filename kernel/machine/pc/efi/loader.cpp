/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot loader
 *   Desktop Boot Loader
 **********************************************************/
#include "efi.h"
#include <machine/boot_info.h>
#include <stddef.h>

// The EFI application the firmware runs: it reads the kernel and the boot archive off the volume it
// was itself loaded from, describes the machine in a BootInfo, leaves boot services and enters the
// kernel. It is the whole of what used to be GRUB plus a Multiboot2 header.
//
// This is a separate program from the kernel, built for a different target by tools/link-efi.py,
// and shares its handoff through <machine/boot_info.h>. See kernel/boot.md.
namespace desktop::efi {
namespace {

using kernel::boot::BootInfo;
using kernel::boot::BootRange;
using kernel::boot::kApTrampolineBase;
using kernel::boot::kApTrampolinePages;
using kernel::boot::kBootInfoMagic;
using kernel::boot::kBootInfoMaxRanges;
using kernel::boot::kBootInfoVersion;

constexpr uint64_t kPageSize = 0x1000;

// Where the kernel reads its BootInfo from: the block is reached as `physical | 0xffffffff80000000`
// through the boot page tables, whose one identity entry is a single gigabyte large page. A block
// above this is a fault on the kernel's first instruction that touches it.
// See kernel/arch/x86_64/boot_tables.cpp.
constexpr uint64_t kBootInfoAddressLimit = 0x40000000;

// Paths on the EFI system partition, laid down by the boot_disk target in the root meson.build.
constexpr const char16_t *kKernelPath = u"\\Desktop\\System\\Kernel";
constexpr const char16_t *kArchivePath = u"\\Desktop\\System\\Boot.img";
constexpr const char16_t *kCommandLinePath = u"\\Desktop\\System\\CommandLine.txt";

// QEMU's debug console, which is where the kernel's own output goes -- see
// kernel/machine/pc/debugcon.cpp. Writes to it are harmless on a machine that has no such port,
// which is what makes it usable after boot services are gone and ConOut with them.
constexpr uint16_t kDebugPort = 0xe9;

SystemTable *System;
BootServices *Boot;
bool BootServicesLive;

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

typedef void(__attribute__((sysv_abi)) * KernelEntry)(const BootInfo *);

uint64_t pagesFor(uint64_t bytes) { return (bytes + kPageSize - 1) / kPageSize; }

void debugPut(char c) {
  asm volatile("outb %0, %1" : : "a"(static_cast<uint8_t>(c)), "Nd"(kDebugPort));
}

void debug(const char *text) {
  for (; *text; ++text) {
    debugPut(*text);
  }
  debugPut('\n');
}

void debugHex(const char *label, uint64_t value) {
  static const char kDigits[] = "0123456789abcdef";
  for (const char *at = label; *at; ++at) {
    debugPut(*at);
  }
  debugPut('=');
  debugPut('0');
  debugPut('x');
  bool leading = true;
  for (int shift = 60; shift >= 0; shift -= 4) {
    auto digit = static_cast<unsigned>((value >> shift) & 0xf);
    if (digit || !leading || shift == 0) {
      leading = false;
      debugPut(kDigits[digit]);
    }
  }
  debugPut('\n');
}

// Says what went wrong on whatever is still able to say it, and stops. Nothing here is recoverable:
// every caller has already failed to produce a machine the kernel could run on.
[[noreturn]] void fail(const char16_t *message, const char *debugMessage) {
  debug(debugMessage);
  if (BootServicesLive && System->consoleOut) {
    System->consoleOut->outputString(System->consoleOut, u"\r\nDesktop: ");
    System->consoleOut->outputString(System->consoleOut, message);
    System->consoleOut->outputString(System->consoleOut, u"\r\n");
  }

  for (;;) {
    asm volatile("cli; hlt");
  }
}

// Everything the loader reads is a file on the EFI system partition, and every read is the same
// three steps: ask how big it is, find room, fill it. `address` is an in/out page allocation
// constraint when `pages` is set -- the caller's limit going in, where it landed coming out.
uint64_t fileSize(FileProtocol *file) {
  // Room for the fixed part and a name; the firmware sizes its answer to include both.
  uint8_t buffer[512];
  uint64_t size = sizeof(buffer);
  if (file->getInfo(file, &kFileInfo, &size, buffer) != kSuccess) {
    fail(u"cannot size a file on the boot volume", "boot: EFI_FILE_PROTOCOL.GetInfo failed");
  }

  return reinterpret_cast<const FileInfo *>(buffer)->fileSize;
}

void readFully(FileProtocol *file, void *into, uint64_t size) {
  auto *at = static_cast<uint8_t *>(into);
  while (size) {
    uint64_t chunk = size;
    if (file->read(file, &chunk, at) != kSuccess) {
      fail(u"cannot read a file on the boot volume", "boot: EFI_FILE_PROTOCOL.Read failed");
    }

    if (!chunk) {
      fail(u"a file on the boot volume ended early", "boot: short read");
    }

    at += chunk;
    size -= chunk;
  }
}

FileProtocol *openFile(FileProtocol *root, const char16_t *path) {
  FileProtocol *file = nullptr;
  if (root->open(root, &file, path, kFileModeRead, 0) != kSuccess) {
    return nullptr;
  }

  return file;
}

// The volume this loader was loaded from, which is where everything else it needs is: the machine
// may have several EFI system partitions, and the one that started us is the one that meant to.
FileProtocol *openBootVolume(Handle image) {
  LoadedImageProtocol *loaded = nullptr;
  if (Boot->handleProtocol(image, &kLoadedImageProtocol, reinterpret_cast<void **>(&loaded)) !=
      kSuccess) {
    fail(u"the firmware does not describe this loader", "boot: no EFI_LOADED_IMAGE_PROTOCOL");
  }

  SimpleFileSystemProtocol *filesystem = nullptr;
  if (Boot->handleProtocol(loaded->deviceHandle, &kSimpleFileSystemProtocol,
                           reinterpret_cast<void **>(&filesystem)) != kSuccess) {
    fail(u"the volume this loader came from has no file system",
         "boot: no EFI_SIMPLE_FILE_SYSTEM_PROTOCOL");
  }

  FileProtocol *root = nullptr;
  if (filesystem->openVolume(filesystem, &root) != kSuccess) {
    fail(u"cannot open the boot volume", "boot: OpenVolume failed");
  }

  return root;
}

// Places every PT_LOAD at its own p_paddr, as one allocation spanning all of them: the kernel is
// linked to run at fixed addresses and is not relocatable, so this either lands where it was linked
// or does not boot. Only p_filesz is copied -- the kernel's entry clears .bss itself.
// What the firmware says owns a range it would not give us. The kernel is linked non-PIC at
// physical_load_addr, so a refusal here is only recoverable by relinking it somewhere else -- and
// which address to choose, or whether the conflict is something stranger than a reserved region,
// is a question only the map answers. Boot services are still live, so this can still allocate and
// still reach the screen through fail().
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

  // One allocation for the whole span rather than one per segment: two segments may share a page,
  // and a second AllocateAddress over the same page is refused.
  //
  // Loader code rather than loader data. Firmware that implements the UEFI memory protection policy
  // makes every data type non-executable, and a kernel in one of them faults on its first
  // instruction -- with no handler, which is a triple fault and a reset. QEMU's firmware protects
  // nothing, so either type worked there.
  PhysicalAddress base = lowest & ~(kPageSize - 1);
  auto pages = pagesFor(highest - base);
  if (Boot->allocatePages(AllocateType::kAddress, MemoryType::kLoaderCode, pages, &base) !=
      kSuccess) {
    debugHex("boot: wanted kernel at", lowest);
    describeConflict(base, pages * kPageSize);
    fail(u"the firmware is using the memory this kernel is linked to run in",
         "boot: AllocatePages(AllocateAddress) failed for the kernel");
  }

  // And writable as well as executable, which no single memory type asks for: the kernel's first
  // instructions build the page tables it then loads, so it writes its own .bss while running from
  // its own .text. Firmware that publishes no attribute protocol is firmware that applies no
  // policy, so there is nothing to undo there.
  MemoryAttributeProtocol *attributes = nullptr;
  if (Boot->locateProtocol(&kMemoryAttributeProtocol, nullptr,
                           reinterpret_cast<void **>(&attributes)) == kSuccess &&
      attributes) {
    auto extent = pages * kPageSize;
    auto cleared = attributes->clearMemoryAttributes(attributes, base, extent,
                                                     kMemoryReadOnly | kMemoryExecuteProtect);
    debugHex("boot: cleared kernel protections", cleared);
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

  // The entry is a virtual address; the segment holding it says what that is physically.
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

bool framebufferLayout(const GraphicsOutputModeInformation &format, FramebufferLayout &layout) {
  layout = {};
  layout.width = format.horizontalResolution;
  layout.height = format.verticalResolution;
  if (format.pixelFormat == 0 || format.pixelFormat == 1) {
    layout.redMask = format.pixelFormat == 0 ? 0xff : 0xff0000;
    layout.greenMask = 0xff00;
    layout.blueMask = format.pixelFormat == 0 ? 0xff0000 : 0xff;
    layout.reservedMask = 0xff000000;
    layout.bytesPerPixel = 4;
  } else if (format.pixelFormat == 2) {
    layout.redMask = format.pixelInformation.redMask;
    layout.greenMask = format.pixelInformation.greenMask;
    layout.blueMask = format.pixelInformation.blueMask;
    layout.reservedMask = format.pixelInformation.reservedMask;
    auto bits = layout.redMask | layout.greenMask | layout.blueMask | layout.reservedMask;
    while (bits) {
      ++layout.bytesPerPixel;
      bits >>= 8;
    }
  } else {
    return false;
  }

  auto pitch = uint64_t{format.pixelsPerScanLine} * layout.bytesPerPixel;
  if (pitch > UINT32_MAX)
    return false;
  layout.stride = static_cast<uint32_t>(pitch);
  return layout.valid(UINT64_MAX);
}

// Select the largest directly addressable mode before leaving boot services. A failed
// mode change keeps the firmware's current mode; no GOP entry point is retained by the OS.
// One channel's value where its mask wants it. The mask is contiguous, which framebufferLayout has
// already established, so its lowest set bit is the shift and its width is what survives of a byte.
uint32_t channelValue(uint32_t mask, uint8_t value) {
  if (!mask) {
    return 0;
  }

  uint32_t shift = 0;
  while (!((mask >> shift) & 1)) {
    ++shift;
  }

  uint32_t width = 0;
  while ((mask >> (shift + width)) & 1) {
    ++width;
  }

  return static_cast<uint32_t>(value >> (8 - width)) << shift;
}

// Fills the scanout the kernel is about to inherit, so that a machine which then shows nothing has
// said something: the colour means the firmware started this loader, the mode it chose is one the
// panel displays, and the aperture in BootInfo reaches it. What replaces it is the kernel's own
// console, a moment later. A screen that stays this colour is a kernel that stopped before it could
// draw, which is otherwise indistinguishable from firmware that never ran anything.
void markFramebuffer(const BootInfo *info, uint8_t red, uint8_t green, uint8_t blue) {
  if (!info->framebufferBase || !info->framebuffer.valid(info->framebufferSize)) {
    return;
  }

  const auto &layout = info->framebuffer;
  auto value = channelValue(layout.redMask, red) | channelValue(layout.greenMask, green) |
               channelValue(layout.blueMask, blue);

  auto *scanout = reinterpret_cast<volatile uint8_t *>(info->framebufferBase);
  for (uint32_t y = 0; y < layout.height; ++y) {
    auto *row = scanout + static_cast<uint64_t>(y) * layout.stride;
    for (uint32_t x = 0; x < layout.width; ++x) {
      auto *pixel = row + static_cast<uint64_t>(x) * layout.bytesPerPixel;
      for (uint32_t byte = 0; byte < layout.bytesPerPixel; ++byte) {
        pixel[byte] = static_cast<uint8_t>(value >> (byte * 8));
      }
    }
  }
}

void readFramebuffer(BootInfo *info) {
  GraphicsOutputProtocol *graphics = nullptr;
  if (Boot->locateProtocol(&kGraphicsOutputProtocol, nullptr,
                           reinterpret_cast<void **>(&graphics)) != kSuccess ||
      !graphics || !graphics->mode || !graphics->mode->info) {
    return;
  }
  auto bestMode = graphics->mode->mode;
  FramebufferLayout current{};
  uint64_t bestArea = framebufferLayout(*graphics->mode->info, current)
                          ? uint64_t{current.width} * current.height
                          : 0;
  for (uint32_t index = 0; index < graphics->mode->maxMode; ++index) {
    uint64_t size = 0;
    GraphicsOutputModeInformation *candidate = nullptr;
    if (graphics->queryMode(graphics, index, &size, &candidate) != kSuccess)
      continue;
    FramebufferLayout layout{};
    if (candidate && size >= sizeof(*candidate) && framebufferLayout(*candidate, layout)) {
      auto area = uint64_t{layout.width} * layout.height;
      if (area > bestArea) {
        bestMode = index;
        bestArea = area;
      }
    }
    if (candidate)
      Boot->freePool(candidate);
  }
  if (bestMode != graphics->mode->mode && graphics->setMode(graphics, bestMode) != kSuccess) {
    debug("boot: GOP mode selection failed; retaining current mode\n");
  }
  const auto *mode = graphics->mode;
  FramebufferLayout layout{};
  if (!mode || !mode->info || !framebufferLayout(*mode->info, layout))
    return;
  if (!mode->frameBufferBase || !layout.valid(mode->frameBufferSize) ||
      mode->frameBufferBase > UINT64_MAX - (kPageSize - 1) ||
      mode->frameBufferSize > UINT64_MAX - mode->frameBufferBase - (kPageSize - 1)) {
    debug("boot: invalid GOP framebuffer\n");
    return;
  }
  info->framebufferBase = mode->frameBufferBase;
  info->framebufferSize = mode->frameBufferSize;
  info->framebuffer = layout;
}

// Memory the kernel may hand out. Everything the firmware still owns after ExitBootServices is
// left out: runtime services, the ACPI tables ACPICA is about to read, and anything mapped rather
// than backed by RAM. What the loader itself allocated stays in, and BootInfo::reserved names the
// part of it that must not be handed out.
bool usable(MemoryType type) {
  switch (type) {
  case MemoryType::kConventional:
  case MemoryType::kBootServicesCode:
  case MemoryType::kBootServicesData:
  case MemoryType::kLoaderCode:
  case MemoryType::kLoaderData:
    return true;

  default:
    return false;
  }
}

// This runs after ExitBootServices, so ConOut is gone and fail() reaches nothing but the debug
// port -- which a real PC decodes as nothing. Whatever happens here has to be survivable.
void describeMemory(BootInfo *info, const uint8_t *map, uint64_t mapSize, uint64_t descriptorSize) {
  uint64_t droppedRanges = 0;
  uint64_t droppedBytes = 0;

  auto append = [&](uint64_t start, uint64_t end) {
    if (start >= end)
      return;

    if (info->rangeCount) {
      auto &last = info->ranges[info->rangeCount - 1];
      if (last.start + last.size == start) {
        last.size += end - start;
        return;
      }
    }

    // Full. Refusing to boot over a fragmented memory map is worse than booting with less of it,
    // so the smallest range loses: keeping the largest is what keeps the most memory. Compacting
    // preserves the ascending order the coalescing above depends on.
    if (info->rangeCount == kBootInfoMaxRanges) {
      uint32_t smallest = 0;
      for (uint32_t i = 1; i < info->rangeCount; ++i) {
        if (info->ranges[i].size < info->ranges[smallest].size) {
          smallest = i;
        }
      }

      ++droppedRanges;
      if (info->ranges[smallest].size >= end - start) {
        droppedBytes += end - start;
        return;
      }

      droppedBytes += info->ranges[smallest].size;
      for (uint32_t i = smallest; i + 1 < info->rangeCount; ++i) {
        info->ranges[i] = info->ranges[i + 1];
      }

      --info->rangeCount;
    }

    info->ranges[info->rangeCount++] = BootRange{start, end - start};
  };

  auto scanoutStart = info->framebufferBase & ~(kPageSize - 1);
  auto scanoutEnd =
      (info->framebufferBase + info->framebufferSize + kPageSize - 1) & ~(kPageSize - 1);

  // In ascending order, which UEFI does not promise. append() only coalesces with the range it
  // added last, so one descriptor out of order splits what is really one run into two entries and
  // every later one counts against the cap. Selecting the next smallest start costs a second pass
  // over the map per range and needs no memory, which after ExitBootServices there is no way to
  // obtain.
  uint64_t previous = 0;
  bool first = true;
  for (;;) {
    const MemoryDescriptor *next = nullptr;
    for (uint64_t at = 0; at < mapSize; at += descriptorSize) {
      const auto *descriptor = reinterpret_cast<const MemoryDescriptor *>(map + at);
      if (!usable(descriptor->type) || !descriptor->pageCount) {
        continue;
      }

      if (!first && (descriptor->physicalStart <= previous)) {
        continue;
      }

      if (!next || (descriptor->physicalStart < next->physicalStart)) {
        next = descriptor;
      }
    }

    if (!next) {
      break;
    }

    previous = next->physicalStart;
    first = false;

    auto start = next->physicalStart;
    auto end = start + next->pageCount * kPageSize;
    if (info->framebufferBase && start < scanoutEnd && end > scanoutStart) {
      append(start, scanoutStart > start ? scanoutStart : start);
      append(scanoutEnd < end ? scanoutEnd : end, end);
    } else {
      append(start, end);
    }
  }

  if (droppedRanges) {
    debugHex("boot: memory ranges dropped", droppedRanges);
    debugHex("boot: bytes dropped", droppedBytes);
  }

  if (!info->rangeCount) {
    fail(u"the firmware describes no usable memory", "boot: empty memory map");
  }
}

// Leaves boot services and fills in the memory map in one step, because the two cannot be
// separated: the key GetMemoryMap returns is only valid until the next allocation, and
// ExitBootServices is the call that checks it. The buffer is taken first and sized with slack for
// exactly that reason.
void exitBootServices(Handle image, BootInfo *info) {
  uint64_t mapSize = 0;
  uint64_t mapKey = 0;
  uint64_t descriptorSize = 0;
  uint32_t descriptorVersion = 0;
  if (Boot->getMemoryMap(&mapSize, nullptr, &mapKey, &descriptorSize, &descriptorVersion) !=
      kBufferTooSmall) {
    fail(u"the firmware will not describe this machine's memory",
         "boot: GetMemoryMap did not report a size");
  }

  // Room for the descriptors this call is about to add, since taking the buffer changes the map.
  // Generous, because the retry below runs with whatever this took and has nothing left to
  // allocate: AllocatePool can split a descriptor of its own, and firmware is free to add more
  // between the two calls.
  mapSize += 16 * descriptorSize + kPageSize;
  uint8_t *map = nullptr;
  if (Boot->allocatePool(MemoryType::kLoaderData, mapSize, reinterpret_cast<void **>(&map)) !=
      kSuccess) {
    fail(u"cannot allocate room for the memory map", "boot: AllocatePool failed");
  }

  // Twice at most: the first attempt can lose the race with a firmware event, and the retry runs
  // with a buffer that is already large enough and nothing left to allocate.
  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    auto size = mapSize;
    if (Boot->getMemoryMap(&size, reinterpret_cast<MemoryDescriptor *>(map), &mapKey,
                           &descriptorSize, &descriptorVersion) != kSuccess) {
      fail(u"the firmware will not describe this machine's memory", "boot: GetMemoryMap failed");
    }

    if (Boot->exitBootServices(image, mapKey) == kSuccess) {
      // Nothing is allowed to call a boot service from here on, and the firmware's interrupt
      // handlers are gone whether or not it masked them on the way out.
      asm volatile("cli");
      BootServicesLive = false;
      describeMemory(info, map, size, descriptorSize);
      return;
    }
  }

  fail(u"the firmware would not release the machine", "boot: ExitBootServices failed twice");
}
} // namespace
} // namespace desktop::efi

extern "C" desktop::efi::Status efi_main(desktop::efi::Handle image,
                                         desktop::efi::SystemTable *systemTable) {
  using namespace desktop::efi;

  System = systemTable;
  Boot = systemTable->bootServices;
  BootServicesLive = true;

  // Otherwise the firmware resets the machine five minutes after it started this loader, which on
  // a slow disk is a reboot in the middle of a boot.
  Boot->setWatchdogTimer(0, 0, 0, nullptr);
  debug("boot: Desktop EFI loader");

  // Before anything else is allocated, because this address is not ours to choose: the kernel
  // starts its application processors on a trampoline that must live where startup.S was
  // assembled to run. Claiming it as loader data is what puts it in the memory map as usable, and
  // so in the page database that boot reserves it out of. QEMU describes low memory as
  // conventional and this always held; real firmware is under no such obligation.
  PhysicalAddress trampoline = kApTrampolineBase;
  if (Boot->allocatePages(AllocateType::kAddress, MemoryType::kLoaderData, kApTrampolinePages,
                          &trampoline) != kSuccess) {
    debugHex("boot: wanted the trampoline at", kApTrampolineBase);
    fail(u"the firmware is using the low memory this kernel starts its processors from",
         "boot: AllocatePages(AllocateAddress) failed for the AP trampoline");
  }

  // Not named in BootInfo::reserved. The pages have to be in the database for anything to reserve
  // them, and archReserveBootPages is what does that -- before publishFreePages, so nothing can
  // take them in between.

  PhysicalAddress infoAddress = kBootInfoAddressLimit - 1;
  if (Boot->allocatePages(AllocateType::kMaxAddress, MemoryType::kLoaderData,
                          pagesFor(sizeof(BootInfo)), &infoAddress) != kSuccess) {
    fail(u"cannot allocate the boot information block", "boot: AllocatePages failed for BootInfo");
  }

  auto *info = reinterpret_cast<BootInfo *>(infoAddress);
  for (uint64_t at = 0; at < sizeof(BootInfo); ++at) {
    reinterpret_cast<uint8_t *>(info)[at] = 0;
  }

  info->magic = kBootInfoMagic;
  info->version = kBootInfoVersion;
  info->size = sizeof(BootInfo);
  info->reserved[info->reservedCount++] =
      BootRange{infoAddress, pagesFor(sizeof(BootInfo)) * kPageSize};

  auto *root = openBootVolume(image);

  auto *kernelFile = openFile(root, kKernelPath);
  if (!kernelFile) {
    fail(u"there is no kernel on the boot volume", "boot: cannot open the kernel");
  }

  auto kernelSize = fileSize(kernelFile);
  void *kernelImage = nullptr;
  if (Boot->allocatePool(MemoryType::kBootServicesData, kernelSize, &kernelImage) != kSuccess) {
    fail(u"cannot allocate room to read the kernel", "boot: AllocatePool failed for the kernel");
  }

  readFully(kernelFile, kernelImage, kernelSize);
  kernelFile->close(kernelFile);
  auto entry = loadKernel(static_cast<const uint8_t *>(kernelImage));
  Boot->freePool(kernelImage);
  debugHex("boot: kernel entry", entry);

  auto *archiveFile = openFile(root, kArchivePath);
  if (!archiveFile) {
    fail(u"there is no boot archive on the boot volume", "boot: cannot open the boot archive");
  }

  info->archiveSize = fileSize(archiveFile);
  PhysicalAddress archive = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData,
                          pagesFor(info->archiveSize), &archive) != kSuccess) {
    fail(u"cannot allocate room for the boot archive",
         "boot: AllocatePages failed for the boot archive");
  }

  info->archiveBase = archive;
  readFully(archiveFile, reinterpret_cast<void *>(archive), info->archiveSize);
  archiveFile->close(archiveFile);
  debugHex("boot: boot archive", archive);

  // Optional, and empty when the file is absent or blank: a machine with nothing to say boots with
  // the log level and trace mask the build was configured with.
  if (auto *commandLineFile = openFile(root, kCommandLinePath)) {
    auto size = fileSize(commandLineFile);
    if (size > sizeof(info->commandLine) - 1) {
      size = sizeof(info->commandLine) - 1;
    }

    readFully(commandLineFile, info->commandLine, size);
    commandLineFile->close(commandLineFile);

    // The file is written by a text editor or by tools/run.py, so it may end in a newline that is
    // no part of the line.
    for (uint64_t at = 0; at < size; ++at) {
      if (info->commandLine[at] == '\r' || info->commandLine[at] == '\n') {
        info->commandLine[at] = '\0';
        break;
      }
    }
  }

  root->close(root);

  readAcpiPointer(info);
  if (!info->acpiRsdp) {
    fail(u"this machine's firmware publishes no ACPI tables", "boot: no ACPI table in EFI config");
  }

  readFramebuffer(info);
  // Blue: the firmware ran this loader, the mode it chose is one the panel shows, and the aperture
  // in BootInfo reaches it.
  markFramebuffer(info, 0x00, 0x00, 0x60);
  exitBootServices(image, info);

  // Green: the firmware released the machine and this is still running. Everything after it is the
  // kernel's, and the kernel paints over this as soon as it has a console -- so green that stays is
  // a kernel that did not reach one, and blue that stays is a machine that never got this far.
  markFramebuffer(info, 0x00, 0x50, 0x00);

  reinterpret_cast<KernelEntry>(entry)(info);
  fail(u"the kernel returned", "boot: the kernel returned");
}

// Clang emits calls to these for structure copies and initialization whatever the source says, and
// /nodefaultlib means there is no library to resolve them against.
extern "C" void *memcpy(void *to, const void *from, size_t size) {
  auto *out = static_cast<uint8_t *>(to);
  const auto *in = static_cast<const uint8_t *>(from);
  for (size_t at = 0; at < size; ++at) {
    out[at] = in[at];
  }

  return to;
}

extern "C" void *memset(void *to, int value, size_t size) {
  auto *out = static_cast<uint8_t *>(to);
  for (size_t at = 0; at < size; ++at) {
    out[at] = static_cast<uint8_t>(value);
  }

  return to;
}
