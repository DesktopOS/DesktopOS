/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot loader
 *   Desktop Boot Loader
 **********************************************************/
#include "efi.h"
#include "random.h"
#include "splash.h"
#include "tftp.h"
#include <desktop/firmware_variables.h>
#include <machine/boot_info.h>
#include <stddef.h>

// The EFI application the firmware runs. It reads the kernel and boot archive from the volume or
// network boot server it was loaded from, describes the machine in a BootInfo, exits boot services
// and enters the kernel.
//
// A separate program from the kernel, built for a different target by tools/link-efi.py, sharing
// the handoff structure in <machine/boot_info.h>. See kernel/boot.md.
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

constexpr uint64_t kPageSize = 0x1000;

// The kernel reads its BootInfo as `physical | 0xffffffff80000000` through the boot page tables,
// whose only identity entry is one 1 GB large page. A block above this faults on the kernel's
// first access to it. See kernel/arch/x86_64/boot_tables.cpp.
constexpr uint64_t kBootInfoAddressLimit = 0x40000000;

// The loader's files, by leaf name in the directory the loader itself came from: \EFI\BOOT\ on a
// stick or the build's boot disk, \EFI\DesktopOS\ when installed beside another system, or the
// boot file's directory on a network boot server. See kernel/boot.md.
constexpr const char16_t *kKernelName = u"Kernel";
constexpr const char16_t *kArchiveName = u"Boot.img";
constexpr const char16_t *kCommandLineName = u"CommandLine.txt";

// The boot counter sysinstall leaves beside a build it has just installed: one ASCII digit, the
// boots the build may still make without reaching the desktop. See kernel/boot.md#falling-back.
constexpr const char16_t *kTriesName = u"Tries";

// Where sysinstall keeps the build it replaced, beside this one, by the name of this loader's own
// file there. And what a loader whose count ran out passes to that build's loader, as its load
// options, so that one knows.
constexpr const char16_t *kPreviousSuffix = u".previous";
constexpr const char16_t *kLoaderName = u"BOOTX64.EFI";
constexpr char16_t kFallingBack[] = u"fallback";

// Disk images to place in memory, loaded in order until one is absent. Neither boot disk the build
// makes for QEMU carries them; the RAM disk and network media do. See kernel/boot.md.
constexpr const char16_t *kRamDiskNames[] = {
    u"RamDisk0.img",
    u"RamDisk1.img",
    u"RamDisk2.img",
    u"RamDisk3.img",
};
static_assert(sizeof(kRamDiskNames) / sizeof(kRamDiskNames[0]) ==
              kernel::boot::kBootInfoMaxRamDisks);

// The block size drivers/ramdisk serves, which every image the build makes is a multiple of.
constexpr uint64_t kRamDiskBlockSize = 512;

// The loader's own log, for machines with no other way to see it. Written before exiting boot
// services, beside the loader's other files; read by removing the drive and mounting it (the EFI
// system partition is FAT). tools/deploy.py reads it back.
constexpr const char16_t *kBootLogName = u"BootLog.txt";

// QEMU's debug console, where the kernel's own output goes (see kernel/machine/pc/debugcon.cpp).
// Writing to it is harmless on machines without the port, so it remains usable after boot services
// and ConOut are gone.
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
constexpr uint32_t kProgramFlagExecute = 1;

// The kernel entry point, called with the System V ABI and a pointer to the BootInfo.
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

// The loader's log, kept until it can be written out. A fixed buffer rather than an allocation, so
// it still works when the reason for logging is a failed allocation.
char BootLog[8192];
uint64_t BootLogUsed;

void record(const char *text) {
  for (; *text && (BootLogUsed < sizeof(BootLog) - 1); ++text) {
    BootLog[BootLogUsed++] = *text;
  }
}

void recordHex(const char *label, uint64_t value) {
  static const char kDigits[] = "0123456789abcdef";
  record(label);
  record("=0x");

  bool leading = true;
  for (int shift = 60; shift >= 0; shift -= 4) {
    auto digit = static_cast<unsigned>((value >> shift) & 0xf);
    if (digit || !leading || shift == 0) {
      leading = false;
      BootLog[BootLogUsed < sizeof(BootLog) - 1 ? BootLogUsed++ : BootLogUsed] = kDigits[digit];
    }
  }

  record("\r\n");
}

void recordNumber(uint64_t value) {
  char digits[24];
  unsigned count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value);
  while (count && BootLogUsed < sizeof(BootLog) - 1) {
    BootLog[BootLogUsed++] = digits[--count];
  }
}

// Writes the log to the boot volume. Called last so everything has been recorded, and before
// ExitBootServices, after which there is no file system.
void writeBootLog(FileProtocol *directory) {
  FileProtocol *file = nullptr;
  if (directory->open(directory, &file, kBootLogName,
                      kFileModeRead | kFileModeWrite | kFileModeCreate, 0) != kSuccess) {
    debug("boot: could not open the boot log");
    return;
  }

  auto size = BootLogUsed;
  file->write(file, &size, BootLog);
  file->flush(file);
  file->close(file);
}

// Reports the failure wherever it can still be seen, and halts. Nothing here is recoverable.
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

// Room for the loader's directory on its volume, which is two or three short names in practice.
constexpr uint64_t kMaxDirectoryLength = 256;

// Where the loader's files come from: the volume it was loaded from, or, when the firmware fetched
// it over the network, the TFTP server that sent it. Either way a file is read whole into boot
// services memory, which the caller frees once it has placed the contents.
struct Medium {
  // The image the firmware started, which describes this loader.
  LoadedImageProtocol *loaded = nullptr;

  // The directory on the EFI system partition that the loader was loaded from, and its path there.
  // Null and empty when booted over the network.
  FileProtocol *folder = nullptr;
  char16_t path[kMaxDirectoryLength]{};

  // The network boot's TFTP client, the server that sent this loader, and the directory the loader
  // was in on that server, with a trailing slash unless it is the root.
  PxeBaseCodeProtocol *pxe = nullptr;
  IpAddress server{};
  uint8_t directory[128]{};
  uint64_t directoryLength = 0;
};

uint64_t fileSize(FileProtocol *file) {
  // Room for the fixed part of the info and a name; the firmware sizes its reply to include both.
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

void *allocateFor(uint64_t size) {
  void *buffer = nullptr;
  if (Boot->allocatePool(MemoryType::kBootServicesData, size ? size : 1, &buffer) != kSuccess) {
    debugHex("boot: wanted bytes", size);
    fail(u"cannot allocate room to read a file", "boot: AllocatePool failed for a file");
  }

  return buffer;
}

void *readVolumeFile(FileProtocol *folder, const char16_t *name, uint64_t &size) {
  FileProtocol *file = nullptr;
  if (folder->open(folder, &file, name, kFileModeRead, 0) != kSuccess) {
    return nullptr;
  }

  size = fileSize(file);
  auto *contents = allocateFor(size);
  readFully(file, contents, size);
  file->close(file);
  return contents;
}

// Local ports for the loader's transfers, one each. Above the range firmware picks its own from.
uint16_t NextTftpPort = 50000;

// The loader's TFTP client's view of the network: datagrams to and from the boot server through
// the firmware's UDP calls, from one local port per transfer. See tftp.h.
struct PxeTransport {
  Medium &medium;
  uint16_t localPort;

  void renew() { localPort = NextTftpPort++; }

  bool send(uint16_t port, const void *data, size_t size) {
    uint16_t destination = port;
    uint16_t source = localPort;
    uint64_t length = size;
    return medium.pxe->udpWrite(medium.pxe, 0, &medium.server, &destination, nullptr, nullptr,
                                &source, nullptr, nullptr, &length, data) == kSuccess;
  }

  // The firmware's own timeout decides how long this waits, a few seconds in edk2.
  bool receive(uint16_t &port, void *data, size_t &size) {
    IpAddress station = medium.pxe->mode->stationIp;
    IpAddress server = medium.server;
    uint16_t destination = localPort;
    uint16_t source = 0;
    uint64_t length = size;
    if (medium.pxe->udpRead(medium.pxe, kUdpAnySourcePort, &station, &destination, &server, &source,
                            nullptr, nullptr, &length, data) != kSuccess) {
      return false;
    }

    port = source;
    size = static_cast<size_t>(length);
    return true;
  }
};

// The firmware's TFTP client, for a server that declines what the loader's own client asks for.
// It sends one block per round trip and first transfers each file in part to learn its size.
void *readFirmwareTftp(Medium &medium, const uint8_t *name, uint64_t &size) {
  uint64_t blockSize = tftp::kBlockSize;
  size = 0;
  auto status = medium.pxe->mtftp(medium.pxe, TftpOperation::kGetFileSize, nullptr, 0, &size,
                                  &blockSize, &medium.server, name, nullptr, 0);
  // A server that answers with an error has no such file. Anything else, such as a timeout, is a
  // network that stopped working, and saying a file is absent would send the search elsewhere.
  if (status == kTftpError) {
    return nullptr;
  }

  if (status != kSuccess) {
    debug(reinterpret_cast<const char *>(name));
    debugHex("boot: TFTP size status", status);
    fail(u"the network boot server did not answer", "boot: TFTP size request failed");
  }

  auto *contents = allocateFor(size);
  auto read = size;
  blockSize = tftp::kBlockSize;
  status = medium.pxe->mtftp(medium.pxe, TftpOperation::kReadFile, contents, 0, &read, &blockSize,
                             &medium.server, name, nullptr, 0);
  if (status != kSuccess || read != size) {
    debug(reinterpret_cast<const char *>(name));
    debugHex("boot: TFTP read status", status);
    fail(u"cannot read a file from the network boot server", "boot: TFTP read failed");
  }

  return contents;
}

// Over the network, files are named in the directory the loader came from on the server.
// tools/netboot.py stages them there.
void *readNetworkFile(Medium &medium, const char16_t *leaf, uint64_t &size) {
  uint8_t name[256];
  uint64_t used = 0;
  for (uint64_t at = 0; at < medium.directoryLength; ++at) {
    name[used++] = medium.directory[at];
  }
  for (; *leaf && used < sizeof(name) - 1; ++leaf) {
    name[used++] = static_cast<uint8_t>(*leaf);
  }
  name[used] = 0;
  const auto *text = reinterpret_cast<const char *>(name);

  PxeTransport transport{medium, NextTftpPort++};
  void *contents = nullptr;
  tftp::Statistics statistics;
  auto result = tftp::read(transport, text, allocateFor, contents, size, statistics);

  record("tftp ");
  record(text);
  if (result == tftp::Result::kSuccess) {
    record(": ");
    recordNumber(size);
    record(" bytes, block ");
    recordNumber(statistics.blockSize);
    record(", window ");
    recordNumber(statistics.windowSize);
    record(", ");
    recordNumber(statistics.timeouts);
    record(" timeouts, ");
    recordNumber(statistics.gaps);
    record(" gaps, ");
    recordNumber(statistics.restarts);
    record(" restarts\r\n");
    debug(text);
    debugHex("boot: TFTP bytes", size);
    return contents;
  }

  if (contents) {
    Boot->freePool(contents);
  }

  if (result == tftp::Result::kNotFound) {
    record(": absent\r\n");
    return nullptr;
  }

  // Declined or failed: the firmware's client is slower, but it is what fetched this loader.
  record(result == tftp::Result::kUnsupported ? ": options declined" : ": failed");
  record(", reading it with the firmware's client\r\n");
  debug(text);
  debug("boot: falling back to the firmware's TFTP client");
  contents = readFirmwareTftp(medium, name, size);
  if (contents) {
    debugHex("boot: TFTP bytes", size);
  }
  return contents;
}

// Where a network-booted loader sends its log, having nowhere to write it. tools/netboot.py and
// tools/run.py --network listen on this port on the boot server.
constexpr uint16_t kBootLogPort = 6970;

void sendBootLog(Medium &medium) {
  PxeTransport transport{medium, kBootLogPort};
  for (uint64_t at = 0; at < BootLogUsed;) {
    auto size = BootLogUsed - at < 1024 ? BootLogUsed - at : 1024;
    transport.send(kBootLogPort, BootLog + at, size);
    at += size;
  }
}

// Reads a file beside the loader whole, or returns null if the medium has none by that name.
void *readFile(Medium &medium, const char16_t *name, uint64_t &size) {
  return medium.folder ? readVolumeFile(medium.folder, name, size)
                       : readNetworkFile(medium, name, size);
}

// The DHCP reply that named this loader, which also names the server and directory it came from.
// A PXE boot server's reply supersedes a proxy DHCP offer, which supersedes the address server's
// acknowledgement: each is only present when the one before it was not the whole answer.
const PxePacket *bootReply(const PxeBaseCodeMode &mode) {
  if (mode.pxeReplyReceived && mode.pxeReply.bootFile[0]) {
    return &mode.pxeReply;
  }

  if (mode.proxyOfferReceived && mode.proxyOffer.bootFile[0]) {
    return &mode.proxyOffer;
  }

  return mode.dhcpAckReceived ? &mode.dhcpAck : nullptr;
}

// The server's address: the packet's next-server field, or failing that the DHCP server identifier
// option, which some servers leave as the only record of who answered.
bool serverAddress(const PxePacket &packet, IpAddress &server) {
  const auto *field = packet.serverAddress;
  if (!(field[0] | field[1] | field[2] | field[3])) {
    field = nullptr;
    for (uint64_t at = 0; at + 1 < sizeof(packet.options);) {
      auto code = packet.options[at];
      if (code == 255) {
        break;
      }
      if (code == 0) {
        ++at;
        continue;
      }

      auto length = packet.options[at + 1];
      if (code == 54 && length == 4 && at + 6 <= sizeof(packet.options)) {
        field = &packet.options[at + 2];
        break;
      }
      at += 2 + length;
    }
  }

  if (!field) {
    return false;
  }

  server = {};
  auto *bytes = reinterpret_cast<uint8_t *>(server.address);
  for (unsigned at = 0; at < 4; ++at) {
    bytes[at] = field[at];
  }
  return true;
}

// The directory of the loader's own file on its volume, such as \EFI\BOOT, from the file path the
// firmware loaded it by: every file-path node of the device path, in order, since firmware may
// split one path across several. Always from the root, so beginning with a separator. The volume's
// root when there is none, or when it names no directory.
void loaderDirectory(const void *filePath, char16_t (&into)[kMaxDirectoryLength]) {
  uint64_t used = 0;
  const auto *node = static_cast<const uint8_t *>(filePath);
  while (node) {
    // Read by bytes, since nodes are not aligned.
    DevicePathNode header{node[0], node[1], {node[2], node[3]}};
    uint64_t length = header.length[0] | uint64_t{header.length[1]} << 8;
    if (header.type == kEndDevicePath || length < sizeof(header)) {
      break;
    }

    if (header.type == kMediaDevicePath && header.subType == kFilePathSubType) {
      const auto *text = node + sizeof(header);
      for (uint64_t at = 0; at + 1 < length - sizeof(header); at += 2) {
        auto unit = static_cast<char16_t>(text[at] | text[at + 1] << 8);
        if (!unit) {
          break;
        }

        // A node may or may not begin with a separator, even the first: HP's firmware names its
        // boot entry's loader as EFI\DesktopOS\BOOTX64.EFI. Some firmware writes forward slashes.
        if (unit == u'/') {
          unit = u'\\';
        }
        if (at == 0 && unit != u'\\' && (!used || into[used - 1] != u'\\') &&
            used < kMaxDirectoryLength - 1) {
          into[used++] = u'\\';
        }
        if (used >= kMaxDirectoryLength - 1) {
          fail(u"the path this loader was loaded from is too long", "boot: loader path too long");
        }
        into[used++] = unit;
      }
    }

    node += length;
  }

  // Up to, not including, the last separator; the root keeps its own.
  while (used && into[used - 1] != u'\\') {
    --used;
  }
  if (used > 1) {
    --used;
  }
  if (!used) {
    into[used++] = u'\\';
  }
  into[used] = 0;
}

// Where this loader came from, which holds everything else it needs: the EFI system partition it
// was loaded from, or the network boot server that sent it. A machine may have several of either;
// the one that started this loader is the intended one.
Medium openBootMedium(Handle image) {
  LoadedImageProtocol *loaded = nullptr;
  if (Boot->handleProtocol(image, &kLoadedImageProtocol, reinterpret_cast<void **>(&loaded)) !=
      kSuccess) {
    fail(u"the firmware does not describe this loader", "boot: no EFI_LOADED_IMAGE_PROTOCOL");
  }

  Medium medium;
  medium.loaded = loaded;
  SimpleFileSystemProtocol *filesystem = nullptr;
  if (Boot->handleProtocol(loaded->deviceHandle, &kSimpleFileSystemProtocol,
                           reinterpret_cast<void **>(&filesystem)) == kSuccess) {
    FileProtocol *root = nullptr;
    if (filesystem->openVolume(filesystem, &root) != kSuccess) {
      fail(u"cannot open the boot volume", "boot: OpenVolume failed");
    }

    loaderDirectory(loaded->filePath, medium.path);
    auto opened = root->open(root, &medium.folder, medium.path, kFileModeRead, 0);
    root->close(root);
    if (opened != kSuccess) {
      fail(u"cannot open the directory this loader is in",
           "boot: cannot open the loader's directory");
    }

    return medium;
  }

  if (Boot->handleProtocol(loaded->deviceHandle, &kPxeBaseCodeProtocol,
                           reinterpret_cast<void **>(&medium.pxe)) != kSuccess ||
      !medium.pxe->mode || !medium.pxe->mode->started || medium.pxe->mode->usingIpv6) {
    fail(u"this loader came from neither a file system nor an IPv4 network boot",
         "boot: no EFI_SIMPLE_FILE_SYSTEM_PROTOCOL or started EFI_PXE_BASE_CODE_PROTOCOL");
  }

  const auto *reply = bootReply(*medium.pxe->mode);
  if (!reply || !serverAddress(*reply, medium.server)) {
    fail(u"the network boot did not say which server sent this loader",
         "boot: no DHCP reply naming a server");
  }

  // The boot file's directory, up to and including its last slash.
  uint64_t length = 0;
  while (length < sizeof(reply->bootFile) && reply->bootFile[length]) {
    ++length;
  }
  while (length && reply->bootFile[length - 1] != '/') {
    --length;
  }
  if (length >= sizeof(medium.directory)) {
    fail(u"the network boot file's directory is too long", "boot: boot file directory too long");
  }
  for (uint64_t at = 0; at < length; ++at) {
    medium.directory[at] = reply->bootFile[at];
  }
  medium.directoryLength = length;

  const auto *address = reinterpret_cast<const uint8_t *>(medium.server.address);
  recordHex("tftp.server", uint64_t{address[0]} << 24 | uint64_t{address[1]} << 16 |
                               uint64_t{address[2]} << 8 | address[3]);
  debug("boot: loading over TFTP");
  return medium;
}

// Whether this loader was started by the one installed after it, whose boots ran out.
bool startedToFallBack(const LoadedImageProtocol &loaded) {
  if (loaded.loadOptionsSize < sizeof(kFallingBack) || !loaded.loadOptions) {
    return false;
  }

  const auto *options = static_cast<const char16_t *>(loaded.loadOptions);
  for (uint64_t at = 0; at < sizeof(kFallingBack) / sizeof(char16_t); ++at) {
    if (options[at] != kFallingBack[at]) {
      return false;
    }
  }
  return true;
}

enum class Count { kUncounted, kCounted, kSpent };

// Counts this boot against the build's boot counter, if its directory has one: a digit left,
// written back one lower in place, so that a stop part way leaves either the old count or the new
// one. kSpent means none were left, or the counter is not a digit; this build has had its tries.
Count countBoot(FileProtocol *folder, uint32_t &left) {
  FileProtocol *file = nullptr;
  if (folder->open(folder, &file, kTriesName, kFileModeRead | kFileModeWrite, 0) != kSuccess) {
    return Count::kUncounted;
  }

  char digit = 0;
  uint64_t size = 1;
  if ((file->read(file, &size, &digit) != kSuccess) || (size != 1) || (digit < '1') ||
      (digit > '9')) {
    file->close(file);
    return Count::kSpent;
  }

  --digit;
  size = 1;
  auto written = (file->setPosition(file, 0) == kSuccess) &&
                 (file->write(file, &size, &digit) == kSuccess) && (size == 1) &&
                 (file->flush(file) == kSuccess);
  file->close(file);

  // A count that cannot be lowered would let a failing build boot forever, so it counts as spent.
  if (!written) {
    record("tries: could not lower the count\r\n");
    return Count::kSpent;
  }

  left = static_cast<uint32_t>(digit - '0');
  return Count::kCounted;
}

// The unique GUID of the GPT partition the loader came from, out of the hard drive node of its
// device's path. False if the path has none, as on a network boot or an MBR disk.
bool partitionGuid(Handle device, uint8_t (&into)[16]) {
  void *path = nullptr;
  if (Boot->handleProtocol(device, &kDevicePathProtocol, &path) != kSuccess) {
    return false;
  }

  for (const auto *node = static_cast<const uint8_t *>(path); node;) {
    uint64_t length = node[2] | uint64_t{node[3]} << 8;
    if (node[0] == kEndDevicePath || length < sizeof(DevicePathNode)) {
      return false;
    }

    if (node[0] == kMediaDevicePath && node[1] == kHardDriveSubType &&
        length > kHardDriveSignatureType && node[kHardDriveSignatureType] == kGuidSignature) {
      for (unsigned at = 0; at < 16; ++at) {
        into[at] = node[kHardDriveSignature + at];
      }
      return true;
    }

    node += length;
  }
  return false;
}

// Starts the build sysinstall kept when it installed this one, through that build's own loader,
// which reads the files beside it. Told it is a fallback by its load options. Returns only if
// there is no such build or it would not start, which leaves this build to boot after all.
void startPrevious(Handle image, const Medium &medium) {
  // "\EFI\DesktopOS" becomes "\EFI\DesktopOS.previous\BOOTX64.EFI".
  char16_t file[kMaxDirectoryLength + 32];
  uint64_t used = 0;
  auto append = [&](const char16_t *text) {
    for (; *text && used < sizeof(file) / sizeof(file[0]) - 1; ++text) {
      file[used++] = *text;
    }
  };
  append(medium.path);
  append(kPreviousSuffix);
  append(u"\\");
  append(kLoaderName);
  file[used] = 0;

  // The partition's own device path, then the file's node, then the end.
  void *device = nullptr;
  if (Boot->handleProtocol(medium.loaded->deviceHandle, &kDevicePathProtocol, &device) !=
      kSuccess) {
    record("fallback: the boot volume has no device path\r\n");
    return;
  }
  const auto *partition = static_cast<const uint8_t *>(device);

  uint64_t partitionBytes = 0;
  for (const auto *node = partition; node[0] != kEndDevicePath;) {
    uint64_t length = node[2] | uint64_t{node[3]} << 8;
    if (length < sizeof(DevicePathNode)) {
      return;
    }
    partitionBytes += length;
    node += length;
  }

  auto fileBytes = sizeof(DevicePathNode) + (used + 1) * sizeof(char16_t);
  auto *path = static_cast<uint8_t *>(allocateFor(partitionBytes + fileBytes + 4));
  for (uint64_t at = 0; at < partitionBytes; ++at) {
    path[at] = partition[at];
  }
  auto *node = path + partitionBytes;
  node[0] = kMediaDevicePath;
  node[1] = kFilePathSubType;
  node[2] = static_cast<uint8_t>(fileBytes);
  node[3] = static_cast<uint8_t>(fileBytes >> 8);
  for (uint64_t at = 0; at <= used; ++at) {
    node[sizeof(DevicePathNode) + 2 * at] = static_cast<uint8_t>(file[at]);
    node[sizeof(DevicePathNode) + 2 * at + 1] = static_cast<uint8_t>(file[at] >> 8);
  }
  node += fileBytes;
  node[0] = kEndDevicePath;
  node[1] = kEndEntireDevicePath;
  node[2] = 4;
  node[3] = 0;

  Handle previous = nullptr;
  auto status = Boot->loadImage(0, image, path, nullptr, 0, &previous);
  Boot->freePool(path);
  if (status != kSuccess) {
    recordHex("fallback: no previous build to start", status);
    return;
  }

  LoadedImageProtocol *loaded = nullptr;
  if (Boot->handleProtocol(previous, &kLoadedImageProtocol, reinterpret_cast<void **>(&loaded)) ==
      kSuccess) {
    loaded->loadOptions = const_cast<char16_t *>(kFallingBack);
    loaded->loadOptionsSize = sizeof(kFallingBack);
  }

  // This loader's log, since the previous build's loader writes its own beside itself.
  record("fallback: this build's boots ran out; starting the previous build\r\n");
  writeBootLog(medium.folder);
  debug("boot: this build's boots ran out; starting the previous build");

  uint64_t exitSize = 0;
  char16_t *exitData = nullptr;
  status = Boot->startImage(previous, &exitSize, &exitData);
  recordHex("fallback: the previous build would not start", status);
}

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

// String instructions rather than the byte loops below efi_main, for the boot archive and the RAM
// disks, which are megabytes.
void copyBytes(void *to, const void *from, uint64_t size) {
  asm volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(size) : : "memory");
}

void fillZero(void *to, uint64_t size) {
  asm volatile("rep stosb" : "+D"(to), "+c"(size) : "a"(0) : "memory");
}

// Places one disk image in memory and records it, then frees the file's contents. The file is read
// whole first, since its trailer says how large the disk is, and only then is the disk allocated:
// page aligned, because the kernel hands the pages to drivers/ramdisk as they are.
void loadRamDisk(void *contents, uint64_t fileBytes, BootInfo *info) {
  using kernel::boot::kRamDiskTrailerMagic;
  using kernel::boot::RamDiskTrailer;

  auto imageBytes = fileBytes;
  auto diskBytes = fileBytes;
  if (fileBytes >= sizeof(RamDiskTrailer)) {
    const auto *trailer = reinterpret_cast<const RamDiskTrailer *>(
        static_cast<uint8_t *>(contents) + fileBytes - sizeof(RamDiskTrailer));
    bool matches = true;
    for (unsigned at = 0; at < sizeof(kRamDiskTrailerMagic); ++at) {
      matches = matches && (trailer->magic[at] == kRamDiskTrailerMagic[at]);
    }

    if (matches) {
      imageBytes = fileBytes - sizeof(RamDiskTrailer);
      diskBytes = trailer->diskSize;
    }
  }

  if (!diskBytes || (diskBytes % kRamDiskBlockSize) || (imageBytes > diskBytes)) {
    debugHex("boot: RAM disk image bytes", imageBytes);
    debugHex("boot: RAM disk size", diskBytes);
    fail(u"a RAM disk is not a whole number of blocks", "boot: malformed RAM disk");
  }

  PhysicalAddress disk = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData, pagesFor(diskBytes),
                          &disk) != kSuccess) {
    debugHex("boot: RAM disk size", diskBytes);
    fail(u"there is not enough memory for a RAM disk", "boot: AllocatePages failed for a RAM disk");
  }

  auto *at = reinterpret_cast<uint8_t *>(disk);
  copyBytes(at, contents, imageBytes);
  fillZero(at + imageBytes, diskBytes - imageBytes);
  Boot->freePool(contents);

  info->ramDisks[info->ramDiskCount++] = BootRange{disk, diskBytes};
  recordHex("ramdisk.base", disk);
  recordHex("ramdisk.size", diskBytes);
  debugHex("boot: RAM disk", disk);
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

// Memory the kernel may use. Excludes everything the firmware still owns after ExitBootServices:
// runtime services, the ACPI tables ACPICA will read, and anything that is not RAM. Memory the
// loader allocated is included, and BootInfo::reserved names the part that must not be handed out.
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

// The firmware's runtime services, which a panic calls (kernel/watchdog.md#the-panics-text).
bool runtime(MemoryType type) {
  return (type == MemoryType::kRuntimeServicesCode) || (type == MemoryType::kRuntimeServicesData);
}

// Calls `visit` with the start and end of each descriptor of a type `wanted` accepts, in ascending
// order, which UEFI does not guarantee. Callers coalesce with the last range they added, so one
// out-of-order descriptor would split a run into two entries, each counting against a cap.
// Selecting the next smallest start costs one pass over the map per descriptor and needs no memory,
// which cannot be allocated after ExitBootServices.
template <class Wanted, class Visit>
void ascending(const uint8_t *map, uint64_t mapSize, uint64_t descriptorSize, Wanted wanted,
               Visit visit) {
  uint64_t previous = 0;
  bool first = true;
  for (;;) {
    const MemoryDescriptor *next = nullptr;
    for (uint64_t at = 0; at < mapSize; at += descriptorSize) {
      const auto *descriptor = reinterpret_cast<const MemoryDescriptor *>(map + at);
      if (!wanted(descriptor->type) || !descriptor->pageCount) {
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
      return;
    }

    previous = next->physicalStart;
    first = false;
    visit(next->physicalStart, next->physicalStart + next->pageCount * kPageSize);
  }
}

// Runs after ExitBootServices, so ConOut is gone and fail() only reaches the debug port, which a
// real PC does not have. Everything here must be survivable.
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

    // Full. Booting with less memory is better than refusing to boot over a fragmented map, so the
    // smallest range is dropped. Compacting preserves the ascending order the coalescing above
    // depends on.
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

  ascending(map, mapSize, descriptorSize, usable, [&](uint64_t start, uint64_t end) {
    if (info->framebufferBase && start < scanoutEnd && end > scanoutStart) {
      append(start, scanoutStart > start ? scanoutStart : start);
      append(scanoutEnd < end ? scanoutEnd : end, end);
    } else {
      append(start, end);
    }
  });

  if (droppedRanges) {
    debugHex("boot: memory ranges dropped", droppedRanges);
    debugHex("boot: bytes dropped", droppedBytes);
  }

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
void describeRuntime(BootInfo *info, const uint8_t *map, uint64_t mapSize,
                     uint64_t descriptorSize) {
  bool whole = true;
  ascending(map, mapSize, descriptorSize, runtime, [&](uint64_t start, uint64_t end) {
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

// Exits boot services and fills in the memory map together, since they cannot be separated: the key
// GetMemoryMap returns is only valid until the next allocation, and ExitBootServices checks it. So
// the buffer is allocated first, with slack.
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
      // No boot service may be called from here on, and the firmware's interrupt handlers are gone
      // whether or not it masked them.
      asm volatile("cli");
      BootServicesLive = false;
      describeMemory(info, map, size, descriptorSize);
      describeRuntime(info, map, size, descriptorSize);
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

  // Disable the watchdog, which otherwise resets the machine five minutes after the loader starts;
  // on a slow disk that could interrupt boot.
  Boot->setWatchdogTimer(0, 0, 0, nullptr);
  debug("boot: Desktop EFI loader");

  // A build sysinstall installed counts its boots until it reaches the desktop, and one whose
  // count ran out hands over to the build it replaced. Decided before anything is allocated, since
  // the loader handed over to allocates the same fixed pages. See kernel/boot.md#falling-back.
  auto medium = openBootMedium(image);
  auto fellBack = startedToFallBack(*medium.loaded);
  auto triesLeft = desktop::kernel::boot::kBootUncounted;
  if (medium.folder && !fellBack) {
    uint32_t left = 0;
    switch (countBoot(medium.folder, left)) {
    case Count::kUncounted:
      break;
    case Count::kCounted:
      triesLeft = left;
      recordHex("tries.left", left);
      break;
    case Count::kSpent:
      startPrevious(image, medium);
      triesLeft = 0;
      record("fallback: booting this build anyway\r\n");
      break;
    }
  }
  if (fellBack) {
    record("fallback: started by the build installed after this one\r\n");
  }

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
  for (uint64_t at = 0; at < sizeof(BootInfo); ++at) {
    reinterpret_cast<uint8_t *>(info)[at] = 0;
  }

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

  // Before reading anything, since a network boot can spend seconds fetching files. Selecting the
  // mode clears the screen, so the splash follows it.
  readFramebuffer(info);
  drawSplash(*Boot, info->framebufferBase, info->framebuffer);

  // Where this loader came from, so the system can find the boot counter to clear. The directory
  // with '/' separators, as the file system names it; nothing for a network boot.
  info->bootTriesLeft = triesLeft;
  info->bootFlags = fellBack ? desktop::kernel::boot::kBootFellBack : 0;
  if (medium.folder) {
    partitionGuid(medium.loaded->deviceHandle, info->bootPartition);
    for (uint64_t at = 0; medium.path[at] && at < sizeof(info->bootDirectory) - 1; ++at) {
      auto unit = medium.path[at];
      info->bootDirectory[at] =
          (unit == u'\\') ? '/' : (unit < 0x80 ? static_cast<char>(unit) : '?');
    }
  }

  uint64_t kernelSize = 0;
  auto *kernelImage = readFile(medium, kKernelName, kernelSize);
  if (!kernelImage) {
    fail(u"there is no kernel on the boot medium", "boot: cannot open the kernel");
  }

  auto entry = loadKernel(static_cast<const uint8_t *>(kernelImage));
  Boot->freePool(kernelImage);
  debugHex("boot: kernel entry", entry);

  auto *archiveContents = readFile(medium, kArchiveName, info->archiveSize);
  if (!archiveContents) {
    fail(u"there is no boot archive on the boot medium", "boot: cannot open the boot archive");
  }

  PhysicalAddress archive = 0;
  if (Boot->allocatePages(AllocateType::kAnyPages, MemoryType::kLoaderData,
                          pagesFor(info->archiveSize), &archive) != kSuccess) {
    fail(u"cannot allocate room for the boot archive",
         "boot: AllocatePages failed for the boot archive");
  }

  info->archiveBase = archive;
  copyBytes(reinterpret_cast<void *>(archive), archiveContents, info->archiveSize);
  Boot->freePool(archiveContents);
  debugHex("boot: boot archive", archive);

  for (auto *name : kRamDiskNames) {
    uint64_t size = 0;
    auto *contents = readFile(medium, name, size);
    if (!contents) {
      break;
    }

    loadRamDisk(contents, size, info);
  }

  // Optional; absent or empty means the log level and trace mask the build was configured with.
  uint64_t commandLineSize = 0;
  if (auto *commandLine = readFile(medium, kCommandLineName, commandLineSize)) {
    if (commandLineSize > sizeof(info->commandLine) - 1) {
      commandLineSize = sizeof(info->commandLine) - 1;
    }

    copyBytes(info->commandLine, commandLine, commandLineSize);
    Boot->freePool(commandLine);

    // Written by a text editor or tools/run.py, so it may end in a newline that is not part of the
    // line.
    for (uint64_t at = 0; at < commandLineSize; ++at) {
      if (info->commandLine[at] == '\r' || info->commandLine[at] == '\n') {
        info->commandLine[at] = '\0';
        break;
      }
    }
  }

  readAcpiPointer(info);
  if (!info->acpiRsdp) {
    fail(u"this machine's firmware publishes no ACPI tables", "boot: no ACPI table in EFI config");
  }

  info->randomSeedStatus = readRandomSeed(*Boot, info->randomSeed, sizeof(info->randomSeed));
  if (info->randomSeedStatus == kSuccess) {
    info->randomSeedSize = sizeof(info->randomSeed);
  }
  recordHex("random.status", info->randomSeedStatus);
  recordHex("random.bytes", info->randomSeedSize);
  debugHex("boot: firmware random status", info->randomSeedStatus);

  recordHex("framebuffer.base", info->framebufferBase);
  recordHex("framebuffer.size", info->framebufferSize);
  recordHex("framebuffer.width", info->framebuffer.width);
  recordHex("framebuffer.height", info->framebuffer.height);
  recordHex("framebuffer.stride", info->framebuffer.stride);
  recordHex("framebuffer.bytes", info->framebuffer.bytesPerPixel);
  recordHex("kernel.entry", entry);
  recordHex("archive.base", info->archiveBase);
  recordHex("acpi.rsdp", info->acpiRsdp);
  recordHex("bootinfo.at", infoAddress);

  // Written last so everything has been recorded, and here because there is no file system or
  // network after ExitBootServices. A network boot sends it to the server instead.
  if (medium.folder) {
    writeBootLog(medium.folder);
    medium.folder->close(medium.folder);
  } else {
    sendBootLog(medium);
  }

  exitBootServices(image, info);
  reinterpret_cast<KernelEntry>(entry)(info);
  fail(u"the kernel returned", "boot: the kernel returned");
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
