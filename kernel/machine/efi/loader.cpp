/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot loader
 *   Desktop Boot Loader
 **********************************************************/
#include "loader.h"
#include "medium.h"
#include "random.h"
#include "splash.h"
#include <stddef.h>

// The EFI application the firmware runs. It reads the kernel and boot archive from the volume or
// network boot server it was loaded from, exits boot services and enters the kernel, with what the
// kernel needs to know of the machine. What is in this file is the same on every machine; the rest
// is in pc.cpp and arm64.cpp.
//
// A separate program from the kernel, built for a different target by tools/link-efi.py. See
// kernel/boot.md.
namespace desktop::efi {

SystemTable *System;
BootServices *Boot;
bool BootServicesLive;

namespace {

// The loader's files, by leaf name in the directory the loader itself came from: \EFI\BOOT\ on a
// stick or the build's boot disk, \EFI\DesktopOS\ when installed beside another system, or the
// boot file's directory on a network boot server. See kernel/boot.md.
constexpr const char16_t *kKernelName = u"Kernel";
constexpr const char16_t *kArchiveName = u"Boot.img";
constexpr const char16_t *kCommandLineName = u"CommandLine.txt";

// Disk images to place in memory, loaded in order until one is absent. Neither boot disk the build
// makes for QEMU carries them; the RAM disk and network media do. See kernel/boot.md.
constexpr const char16_t *kRamDiskNames[] = {
    u"RamDisk0.img",
    u"RamDisk1.img",
    u"RamDisk2.img",
    u"RamDisk3.img",
};
static_assert(sizeof(kRamDiskNames) / sizeof(kRamDiskNames[0]) == kMaxRamDisks);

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
void readFramebuffer(Handoff &handoff) {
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
  handoff.framebufferBase = mode->frameBufferBase;
  handoff.framebufferSize = mode->frameBufferSize;
  handoff.framebuffer = layout;
}

// Reads a RAM disk's file, whose trailer, if it has one, says how large the disk is.
RamDiskFile ramDiskFile(void *contents, uint64_t fileBytes) {
  RamDiskFile file{contents, fileBytes, fileBytes};
  if (fileBytes >= sizeof(RamDiskTrailer)) {
    const auto *trailer = reinterpret_cast<const RamDiskTrailer *>(
        static_cast<uint8_t *>(contents) + fileBytes - sizeof(RamDiskTrailer));
    bool matches = true;
    for (unsigned at = 0; at < sizeof(kRamDiskTrailerMagic); ++at) {
      matches = matches && (trailer->magic[at] == kRamDiskTrailerMagic[at]);
    }

    if (matches) {
      file.imageBytes = fileBytes - sizeof(RamDiskTrailer);
      file.diskBytes = trailer->diskSize;
    }
  }

  if (!file.diskBytes || (file.diskBytes % kRamDiskBlockSize) ||
      (file.imageBytes > file.diskBytes)) {
    debugHex("boot: RAM disk image bytes", file.imageBytes);
    debugHex("boot: RAM disk size", file.diskBytes);
    fail(u"a RAM disk is not a whole number of blocks", "boot: malformed RAM disk");
  }
  return file;
}

// Optional; absent or empty means the log level and trace mask the build was configured with.
void readCommandLine(Medium &medium, Handoff &handoff) {
  uint64_t size = 0;
  auto *commandLine = readFile(medium, kCommandLineName, size);
  if (!commandLine) {
    return;
  }

  if (size > sizeof(handoff.commandLine) - 1) {
    size = sizeof(handoff.commandLine) - 1;
  }

  copyBytes(handoff.commandLine, commandLine, size);
  Boot->freePool(commandLine);

  // Written by a text editor or tools/run.py, so it may end in a newline that is not part of the
  // line.
  for (uint64_t at = 0; at < size; ++at) {
    if (handoff.commandLine[at] == '\r' || handoff.commandLine[at] == '\n') {
      handoff.commandLine[at] = '\0';
      break;
    }
  }
}

// A build sysinstall installed counts its boots until it reaches the desktop, and one whose count
// ran out hands over to the build it replaced. See kernel/boot.md#falling-back.
void countOrFallBack(Handle image, Medium &medium, SystemBootSource &source) {
  source.triesLeft = kBootUncounted;
  if (startedToFallBack(*medium.loaded)) {
    record("fallback: started by the build installed after this one\r\n");
    source.flags = kBootFellBack;
    return;
  }

  if (!medium.folder) {
    return;
  }

  uint32_t left = 0;
  switch (countBoot(medium.folder, left)) {
  case Count::kUncounted:
    break;
  case Count::kCounted:
    source.triesLeft = left;
    recordHex("tries.left", left);
    break;
  case Count::kSpent:
    startPrevious(image, medium);
    source.triesLeft = 0;
    record("fallback: booting this build anyway\r\n");
    break;
  }
}

// Where this loader came from, so the system can find the boot counter to clear. The directory
// with '/' separators, as the file system names it; nothing for a network boot.
void describeSource(const Medium &medium, SystemBootSource &source) {
  if (!medium.folder) {
    return;
  }

  partitionGuid(medium.loaded->deviceHandle, source.partition);
  for (uint64_t at = 0; medium.path[at] && at < sizeof(source.directory) - 1; ++at) {
    auto unit = medium.path[at];
    source.directory[at] = (unit == u'\\') ? '/' : (unit < 0x80 ? static_cast<char>(unit) : '?');
  }
}

// Exits boot services and reads the memory map together, since they cannot be separated: the key
// GetMemoryMap returns is only valid until the next allocation, and ExitBootServices checks it. So
// the buffer is allocated first, with slack.
MemoryMap exitBootServices(Handle image) {
  uint64_t mapSize = 0;
  uint64_t mapKey = 0;
  uint64_t descriptorSize = 0;
  uint32_t descriptorVersion = 0;
  if (Boot->getMemoryMap(&mapSize, nullptr, &mapKey, &descriptorSize, &descriptorVersion) !=
      kBufferTooSmall) {
    fail(u"the firmware will not describe this machine's memory",
         "boot: GetMemoryMap did not report a size");
  }

  // Room for descriptors this allocation adds to the map. Generous, because the retry below cannot
  // allocate: AllocatePool can split a descriptor, and firmware may add more between the two calls.
  mapSize += 16 * descriptorSize + kPageSize;
  uint8_t *map = nullptr;
  if (Boot->allocatePool(MemoryType::kLoaderData, mapSize, reinterpret_cast<void **>(&map)) !=
      kSuccess) {
    fail(u"cannot allocate room for the memory map", "boot: AllocatePool failed");
  }

  // At most twice: the first attempt can race a firmware event, and the retry has a large enough
  // buffer and nothing left to allocate.
  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    auto size = mapSize;
    if (Boot->getMemoryMap(&size, reinterpret_cast<MemoryDescriptor *>(map), &mapKey,
                           &descriptorSize, &descriptorVersion) != kSuccess) {
      fail(u"the firmware will not describe this machine's memory", "boot: GetMemoryMap failed");
    }

    if (Boot->exitBootServices(image, mapKey) == kSuccess) {
      BootServicesLive = false;
      return {map, size, descriptorSize};
    }
  }

  fail(u"the firmware would not release the machine", "boot: ExitBootServices failed twice");
}
} // namespace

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
} // namespace desktop::efi

extern "C" desktop::efi::Status efi_main(desktop::efi::Handle image,
                                         desktop::efi::SystemTable *systemTable) {
  using namespace desktop;
  using namespace desktop::efi;

  System = systemTable;
  Boot = systemTable->bootServices;
  BootServicesLive = true;

  // Disable the watchdog, which otherwise resets the machine five minutes after the loader starts;
  // on a slow disk that could interrupt boot.
  Boot->setWatchdogTimer(0, 0, 0, nullptr);
  debug("boot: Desktop EFI loader");

  // Too much for the firmware's stack.
  static Handoff handoff;

  // Whether to fall back is decided before anything is allocated, since the loader handed over to
  // may allocate the same fixed pages.
  auto medium = openBootMedium(image);
  countOrFallBack(image, medium, handoff.source);
  describeSource(medium, handoff.source);
  machinePrepare();

  // Before reading anything, since a network boot can spend seconds fetching files. Selecting the
  // mode clears the screen, so the splash follows it.
  readFramebuffer(handoff);
  drawSplash(*Boot, handoff.framebufferBase, handoff.framebuffer);

  uint64_t size = 0;
  auto *kernel = readFile(medium, kKernelName, size);
  if (!kernel) {
    fail(u"there is no kernel on the boot medium", "boot: cannot open the kernel");
  }
  machineLoadKernel(static_cast<const uint8_t *>(kernel), size);
  Boot->freePool(kernel);

  auto *archive = readFile(medium, kArchiveName, size);
  if (!archive) {
    fail(u"there is no boot archive on the boot medium", "boot: cannot open the boot archive");
  }
  machinePlaceArchive(archive, size);

  for (auto *name : kRamDiskNames) {
    auto *contents = readFile(medium, name, size);
    if (!contents) {
      break;
    }
    machinePlaceRamDisk(ramDiskFile(contents, size));
  }

  readCommandLine(medium, handoff);

  handoff.randomSeedStatus = readRandomSeed(*Boot, handoff.randomSeed, sizeof(handoff.randomSeed));
  recordHex("random.status", handoff.randomSeedStatus);
  debugHex("boot: firmware random status", handoff.randomSeedStatus);

  recordHex("framebuffer.base", handoff.framebufferBase);
  recordHex("framebuffer.size", handoff.framebufferSize);
  recordHex("framebuffer.width", handoff.framebuffer.width);
  recordHex("framebuffer.height", handoff.framebuffer.height);
  recordHex("framebuffer.stride", handoff.framebuffer.stride);
  recordHex("framebuffer.bytes", handoff.framebuffer.bytesPerPixel);
  machineDescribe(handoff);

  // Written last so everything has been recorded, and here because there is no file system or
  // network after ExitBootServices.
  writeBootLog(medium);
  if (medium.folder) {
    medium.folder->close(medium.folder);
  }

  machineEnter(handoff, exitBootServices(image));
}

// Clang emits calls to these for structure copies and initialization regardless of the source, and
// /nodefaultlib means no library provides them.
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
