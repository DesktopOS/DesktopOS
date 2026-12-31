/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting the kernel on an ARM machine
 *   Desktop Boot Loader
 **********************************************************/
#include "devicetree.h"
#include "loader.h"

// The kernel is an arm64 Linux boot image, which runs from any multiple of 2 MB and is told about
// the machine in a devicetree. So the loader hands over just what a loader of Linux does: the
// firmware's own devicetree, with the loader's part of it added, and one ramdisk. See
// kernel/boot.md.
namespace desktop::efi {
namespace {

// The configuration table a devicetree is in.
constexpr Guid kDevicetreeTable{
    0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};

// Where the boot protocol lets the image and the devicetree be.
constexpr uint64_t kImageAlignment = 0x200000;

// The header at the start of the image (tools/mkarm64image.py).
struct ImageHeader {
  uint32_t code[2];
  uint64_t textOffset;

  // What the image takes in memory, which is more than the file where it ends with zeros.
  uint64_t imageSize;
  uint64_t flags;
  uint64_t reserved[3];
  uint32_t magic;
  uint32_t reserved1;
};
static_assert(sizeof(ImageHeader) == 64);
constexpr uint32_t kImageMagic = 0x644d5241;

struct Range {
  uint64_t start = 0;
  uint64_t size = 0;
};

const FdtHeader *FirmwareTree;
Range Kernel;
Range Tree;

// The archive's file and the disks', which share the one ramdisk.
void *Archive;
uint64_t ArchiveSize;
RamDiskFile RamDisks[kMaxRamDisks];
unsigned RamDiskCount;

uint64_t allocateRange(uint64_t size, const char16_t *message, const char *debugMessage) {
  PhysicalAddress at = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pagesFor(size), &at) !=
      kSuccess) {
    recordHex("wanted", size);
    fail(message, debugMessage);
  }
  return at;
}

// Puts the ramdisk together as tools/mkinitrd.py does: the archive, and, if there are disks, a page
// that lists them and each of them, every part starting on a page.
Range placeRamdisk() {
  auto paged = [](uint64_t size) { return pagesFor(size) * kPageSize; };
  auto size = ArchiveSize;
  if (RamDiskCount) {
    size = paged(ArchiveSize) + kPageSize;
    for (unsigned i = 0; i < RamDiskCount; ++i) {
      size += paged(RamDisks[i].diskBytes);
    }
  }

  auto start = allocateRange(size, u"there is not enough memory for the boot archive",
                             "boot: AllocatePages failed for the ramdisk");
  auto *at = reinterpret_cast<uint8_t *>(start);
  copyBytes(at, Archive, ArchiveSize);
  Boot->freePool(Archive);
  if (!RamDiskCount) {
    return {start, size};
  }

  fillZero(at + ArchiveSize, paged(ArchiveSize) + kPageSize - ArchiveSize);
  at += paged(ArchiveSize);
  auto *list = reinterpret_cast<RamDiskList *>(at);
  copyBytes(list->magic, kRamDiskListMagic, sizeof(list->magic));
  at += kPageSize;
  for (unsigned i = 0; i < RamDiskCount; ++i) {
    const auto &disk = RamDisks[i];
    list->sizes[i] = disk.diskBytes;
    copyBytes(at, disk.contents, disk.imageBytes);
    fillZero(at + disk.imageBytes, paged(disk.diskBytes) - disk.imageBytes);
    Boot->freePool(disk.contents);
    recordHex("ramdisk.base", reinterpret_cast<uint64_t>(at));
    recordHex("ramdisk.size", disk.diskBytes);
    at += paged(disk.diskBytes);
  }
  return {start, size};
}

// Lists every run of memory the firmware does not give the kernel, and what is not memory between
// them, in the devicetree's copy. The kernel looks only at what its /memory nodes cover.
void reserveUnusable(const MemoryMap &map) {
  // One fewer than there is room for, since there is something to reserve on either side of each.
  static Range runs[kMaxReservations - 1];
  Runs<Range> memory(runs, kMaxReservations - 1);
  ascending(map, usable, [&](uint64_t start, uint64_t end) { memory.append(start, end); });
  if (!memory.count()) {
    fail(u"the firmware describes no usable memory", "boot: empty memory map");
  }

  constexpr uint64_t kEnd = uint64_t{1} << 52;
  auto *tree = reinterpret_cast<void *>(Tree.start);
  uint64_t at = 0;
  uint32_t index = 0;
  for (uint32_t i = 0; i < memory.count(); ++i) {
    if (runs[i].start > at) {
      DevicetreeCopy::reserveMemory(tree, index++, at, runs[i].start - at);
    }
    at = runs[i].start + runs[i].size;
  }
  DevicetreeCopy::reserveMemory(tree, index, at, kEnd - at);
}

// Writes a range back to memory, where the processor reads it with its caches off, and forgets it,
// so that nothing cached hides what the kernel writes before it turns them on.
void cleanToMemory(uint64_t start, uint64_t size) {
  uint64_t type;
  asm volatile("mrs %0, ctr_el0" : "=r"(type));
  auto line = uint64_t{4} << ((type >> 16) & 0xf);
  for (auto at = start & ~(line - 1); at < start + size; at += line) {
    asm volatile("dc civac, %0" : : "r"(at) : "memory");
  }
  asm volatile("dsb sy" : : : "memory");
}
} // namespace

const char16_t *const kLoaderName = u"BOOTAA64.EFI";

// The firmware has the only serial port the loader could know of.
void machineDebugPut(char) {}

void machineHalt() {
  for (;;) {
    asm volatile("wfi");
  }
}

// Words where both sides are aligned to them, which files and pages are.
void copyBytes(void *to, const void *from, uint64_t size) {
  auto *out = static_cast<uint8_t *>(to);
  const auto *in = static_cast<const uint8_t *>(from);
  uint64_t at = 0;
  if (!((reinterpret_cast<uint64_t>(out) | reinterpret_cast<uint64_t>(in)) % 8)) {
    for (; at + 8 <= size; at += 8) {
      *reinterpret_cast<uint64_t *>(out + at) = *reinterpret_cast<const uint64_t *>(in + at);
    }
  }
  for (; at < size; ++at) {
    out[at] = in[at];
  }
}

void fillZero(void *to, uint64_t size) {
  auto *out = static_cast<uint8_t *>(to);
  uint64_t at = 0;
  for (; at < size && (reinterpret_cast<uint64_t>(out + at) % 8); ++at) {
    out[at] = 0;
  }
  for (; at + 8 <= size; at += 8) {
    *reinterpret_cast<uint64_t *>(out + at) = 0;
  }
  for (; at < size; ++at) {
    out[at] = 0;
  }
}

void machinePrepare() {
  for (uint64_t i = 0; i < System->configurationTableEntries; ++i) {
    const auto &entry = System->configurationTable[i];
    if (entry.vendorGuid == kDevicetreeTable) {
      FirmwareTree = static_cast<const FdtHeader *>(entry.vendorTable);
    }
  }
  if (!FirmwareTree) {
    fail(u"this machine's firmware gives no devicetree", "boot: no devicetree in EFI config");
  }
}

void machineLoadKernel(const uint8_t *image, uint64_t size) {
  const auto *header = reinterpret_cast<const ImageHeader *>(image);
  if ((size < sizeof(ImageHeader)) || (header->magic != kImageMagic) ||
      (header->imageSize < size) || header->textOffset) {
    fail(u"the kernel on the boot volume is not an arm64 boot image", "boot: bad image header");
  }

  auto at = allocateRange(header->imageSize + kImageAlignment,
                          u"there is not enough memory for the kernel",
                          "boot: AllocatePages failed for the kernel");
  Kernel = {(at + kImageAlignment - 1) & ~(kImageAlignment - 1), header->imageSize};
  auto *to = reinterpret_cast<uint8_t *>(Kernel.start);
  copyBytes(to, image, size);
  fillZero(to + size, Kernel.size - size);
}

void machinePlaceArchive(void *contents, uint64_t size) {
  Archive = contents;
  ArchiveSize = size;
}

void machinePlaceRamDisk(const RamDiskFile &disk) { RamDisks[RamDiskCount++] = disk; }

void machineDescribe(const Handoff &handoff) {
  auto ramdisk = placeRamdisk();

  const uint64_t ramdiskStart = __builtin_bswap64(ramdisk.start);
  const uint64_t ramdiskEnd = __builtin_bswap64(ramdisk.start + ramdisk.size);
  const uint32_t tries = __builtin_bswap32(handoff.source.triesLeft);

  ChosenProperty properties[8];
  unsigned count = 0;
  auto add = [&](const char *name, const void *value, uint64_t length) {
    properties[count++] = {name, value, static_cast<uint32_t>(length)};
  };
  auto length = [](const char *text) {
    uint64_t count = 0;
    while (text[count]) {
      ++count;
    }
    return count + 1;
  };
  add("linux,initrd-start", &ramdiskStart, sizeof(ramdiskStart));
  add("linux,initrd-end", &ramdiskEnd, sizeof(ramdiskEnd));
  add("bootargs", handoff.commandLine, length(handoff.commandLine));
  if (handoff.randomSeedStatus == kSuccess) {
    add("rng-seed", handoff.randomSeed, sizeof(handoff.randomSeed));
  }

  // The kernel's bootSource reads these.
  add("desktop,boot-partition", handoff.source.partition, sizeof(handoff.source.partition));
  add("desktop,boot-directory", handoff.source.directory, length(handoff.source.directory));
  if (handoff.source.triesLeft != kBootUncounted) {
    add("desktop,boot-tries", &tries, sizeof(tries));
  }
  if (handoff.source.flags & kBootFellBack) {
    add("desktop,boot-fell-back", nullptr, 0);
  }

  DevicetreeCopy copy(FirmwareTree, properties, count);
  auto room = copy.room();
  if (!room || (room > kMaxDevicetreeSize)) {
    fail(u"this machine's devicetree is damaged or too large", "boot: bad devicetree");
  }
  Tree = {allocateRange(room, u"there is not enough memory for the devicetree",
                        "boot: AllocatePages failed for the devicetree"),
          room};
  if (!copy.write(reinterpret_cast<void *>(Tree.start))) {
    fail(u"this machine's devicetree is damaged", "boot: bad devicetree nodes");
  }

  recordHex("kernel.base", Kernel.start);
  recordHex("kernel.size", Kernel.size);
  recordHex("ramdisk.start", ramdisk.start);
  recordHex("ramdisk.bytes", ramdisk.size);
  recordHex("devicetree.firmware", reinterpret_cast<uint64_t>(FirmwareTree));
  recordHex("devicetree.at", Tree.start);
  recordHex("devicetree.room", Tree.size);
}
} // namespace desktop::efi

// Turns translation and the caches off at the level the firmware runs this at, EL2 or EL1, and
// enters the kernel at `entry` as the boot protocol has it, with the devicetree in the first
// register and nothing in the next three. Uses no stack, since what the caches held of it is gone.
extern "C" [[noreturn]] void enterKernel(uint64_t devicetree, uint64_t entry);
extern "C" const uint8_t enterKernelEnd[];

asm(R"(
  .text
  .p2align 6
  .globl enterKernel
enterKernel:
  mrs x2, CurrentEL
  cmp x2, #8
  b.ne 1f
  mrs x2, sctlr_el2
  bic x2, x2, #(1 << 0)
  bic x2, x2, #(1 << 2)
  bic x2, x2, #(1 << 12)
  msr sctlr_el2, x2
  b 2f
1:
  mrs x2, sctlr_el1
  bic x2, x2, #(1 << 0)
  bic x2, x2, #(1 << 2)
  bic x2, x2, #(1 << 12)
  msr sctlr_el1, x2
2:
  isb
  ic iallu
  dsb nsh
  isb
  mov x4, x1
  mov x1, xzr
  mov x2, xzr
  mov x3, xzr
  br x4
  .globl enterKernelEnd
enterKernelEnd:
)");

namespace desktop::efi {
void machineEnter(const Handoff &, const MemoryMap &map) {
  asm volatile("msr daifset, #0xf");
  reserveUnusable(map);

  auto code = reinterpret_cast<uint64_t>(&enterKernel);
  cleanToMemory(Kernel.start, Kernel.size);
  cleanToMemory(Tree.start, Tree.size);
  cleanToMemory(code, reinterpret_cast<uint64_t>(enterKernelEnd) - code);
  enterKernel(Tree.start, Kernel.start);
}
} // namespace desktop::efi
