/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the loader's files come from
 *   Desktop Boot Loader
 **********************************************************/
#include "medium.h"
#include "tftp.h"

namespace desktop::efi {
namespace {

// The boot counter sysinstall leaves beside a build it has just installed: one ASCII digit, the
// boots the build may still make without reaching the desktop. See kernel/boot.md#falling-back.
constexpr const char16_t *kTriesName = u"Tries";

// Where sysinstall keeps the build it replaced, beside this one. And what a loader whose count ran
// out passes to that build's loader, as its load options, so that one knows.
constexpr const char16_t *kPreviousSuffix = u".previous";
constexpr char16_t kFallingBack[] = u"fallback";

// The loader's own log, for machines with no other way to see it. Written before exiting boot
// services, beside the loader's other files; read by removing the drive and mounting it (the EFI
// system partition is FAT). tools/deploy.py reads it back.
constexpr const char16_t *kBootLogName = u"BootLog.txt";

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

} // namespace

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

void *readFile(Medium &medium, const char16_t *name, uint64_t &size) {
  return medium.folder ? readVolumeFile(medium.folder, name, size)
                       : readNetworkFile(medium, name, size);
}

void writeBootLog(Medium &medium) {
  uint64_t size = 0;
  const auto *log = bootLog(size);
  if (!medium.folder) {
    PxeTransport transport{medium, kBootLogPort};
    for (uint64_t at = 0; at < size;) {
      auto length = size - at < 1024 ? size - at : 1024;
      transport.send(kBootLogPort, log + at, length);
      at += length;
    }
    return;
  }

  FileProtocol *file = nullptr;
  if (medium.folder->open(medium.folder, &file, kBootLogName,
                          kFileModeRead | kFileModeWrite | kFileModeCreate, 0) != kSuccess) {
    debug("boot: could not open the boot log");
    return;
  }

  file->write(file, &size, log);
  file->flush(file);
  file->close(file);
}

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

void startPrevious(Handle image, Medium &medium) {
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
  writeBootLog(medium);
  debug("boot: this build's boots ran out; starting the previous build");

  uint64_t exitSize = 0;
  char16_t *exitData = nullptr;
  status = Boot->startImage(previous, &exitSize, &exitData);
  recordHex("fallback: the previous build would not start", status);
}
} // namespace desktop::efi
