/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   UEFI interfaces used by the boot loader
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include <stdint.h>

// The subset of UEFI that kernel/machine/pc/efi/loader.cpp uses, transcribed from the UEFI
// specification rather than taken from edk2.
//
// Every table below is a firmware-owned structure with a fixed layout, so unused members must still
// occupy their slots. They are declared `void *Unused<n>`, one per entry, so adding a call means
// renaming a field rather than recounting offsets.
//
// Compiled for x86_64-unknown-windows-msvc, whose default calling convention is UEFI's, so function
// pointers need no attribute.
namespace desktop::efi {

using Status = uint64_t;
using Handle = void *;
using PhysicalAddress = uint64_t;

constexpr Status kSuccess = 0;

// The high bit of a status marks an error, so these are not small integers.
constexpr Status kError = uint64_t{1} << 63;
constexpr Status kInvalidParameter = kError | 2;
constexpr Status kUnsupported = kError | 3;
constexpr Status kBufferTooSmall = kError | 5;
constexpr Status kDeviceError = kError | 7;
constexpr Status kNotFound = kError | 14;

struct Guid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];

  bool operator==(const Guid &other) const {
    const auto *left = reinterpret_cast<const uint8_t *>(this);
    const auto *right = reinterpret_cast<const uint8_t *>(&other);
    for (unsigned i = 0; i < sizeof(Guid); ++i) {
      if (left[i] != right[i]) {
        return false;
      }
    }
    return true;
  }
};

constexpr Guid kLoadedImageProtocol{
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid kSimpleFileSystemProtocol{
    0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid kDevicePathProtocol{
    0x09576e91, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid kFileInfo{
    0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid kGraphicsOutputProtocol{
    0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
constexpr Guid kRngProtocol{
    0x3152bca5, 0xeade, 0x433d, {0x86, 0x2e, 0xc0, 0x1c, 0xdc, 0x29, 0x1f, 0x44}};
constexpr Guid kRngAlgorithmRaw{
    0xe43176d7, 0xb6e8, 0x4827, {0xb7, 0x84, 0x7f, 0xfd, 0xc4, 0xb6, 0x85, 0x61}};

struct RngProtocol {
  void *unusedGetInfo;
  Status (*getRng)(RngProtocol *self, const Guid *algorithm, uint64_t length, uint8_t *value);
};

// The ACPI 2.0+ table, which has an XSDT. The 1.0 GUID is only a fallback, giving ACPICA a 32-bit
// RSDT.
constexpr Guid kAcpi20Table{
    0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
constexpr Guid kAcpi10Table{
    0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

// The vendor GUID of the loader's own variables, made for this loader.
constexpr Guid kDesktopVariables{
    0x6a3f5e2c, 0x9b1d, 0x4f0e, {0x8c, 0x47, 0x2d, 0x5e, 0x91, 0xa0, 0x3b, 0x7c}};

// The vendor GUID of the TCG's MemoryOverwriteRequestControl variable, whose bit 0 asks the
// firmware to clear memory before the next boot.
constexpr Guid kMemoryOverwriteVariables{
    0xe20939be, 0x32d4, 0x41be, {0xa1, 0x50, 0x89, 0x7f, 0x85, 0xd4, 0x98, 0x29}};

// Variable attributes: kept across a power cycle, and readable only before ExitBootServices, which
// is all the loader needs since the kernel calls no runtime services.
constexpr uint32_t kVariableNonVolatile = 1;
constexpr uint32_t kVariableBootServiceAccess = 2;

enum class AllocateType : uint32_t {
  kAnyPages = 0,
  kMaxAddress = 1,
  kAddress = 2,
};

enum class MemoryType : uint32_t {
  kReserved = 0,
  kLoaderCode = 1,
  kLoaderData = 2,
  kBootServicesCode = 3,
  kBootServicesData = 4,
  kRuntimeServicesCode = 5,
  kRuntimeServicesData = 6,
  kConventional = 7,
  kUnusable = 8,
  kAcpiReclaim = 9,
  kAcpiNonVolatile = 10,
  kMappedIo = 11,
  kMappedIoPortSpace = 12,
  kPalCode = 13,
  kPersistent = 14,
};

// Iterate using the descriptor size GetMemoryMap reports, never sizeof: firmware may return longer
// records than declared here.
struct MemoryDescriptor {
  MemoryType type;
  PhysicalAddress physicalStart;
  uint64_t virtualStart;
  uint64_t pageCount;
  uint64_t attribute;
};

struct TableHeader {
  uint64_t signature;
  uint32_t revision;
  uint32_t headerSize;
  uint32_t crc32;
  uint32_t reserved;
};

struct SimpleTextOutputProtocol {
  void *unusedReset;
  Status (*outputString)(SimpleTextOutputProtocol *self, const char16_t *string);
  void *unusedTestString;
  void *unusedQueryMode;
  void *unusedSetMode;
  void *unusedSetAttribute;
  void *unusedClearScreen;
  void *unusedSetCursorPosition;
  void *unusedEnableCursor;
  void *unusedMode;
};

struct BootServices {
  TableHeader header;

  void *unusedRaiseTpl;
  void *unusedRestoreTpl;

  Status (*allocatePages)(AllocateType type, MemoryType memory, uint64_t pages,
                          PhysicalAddress *address);
  Status (*freePages)(PhysicalAddress address, uint64_t pages);
  Status (*getMemoryMap)(uint64_t *mapSize, MemoryDescriptor *map, uint64_t *mapKey,
                         uint64_t *descriptorSize, uint32_t *descriptorVersion);
  Status (*allocatePool)(MemoryType type, uint64_t size, void **buffer);
  Status (*freePool)(void *buffer);

  void *unusedCreateEvent;
  void *unusedSetTimer;
  void *unusedWaitForEvent;
  void *unusedSignalEvent;
  void *unusedCloseEvent;
  void *unusedCheckEvent;

  void *unusedInstallProtocolInterface;
  void *unusedReinstallProtocolInterface;
  void *unusedUninstallProtocolInterface;
  Status (*handleProtocol)(Handle handle, const Guid *protocol, void **interface);
  void *unusedReserved;
  void *unusedRegisterProtocolNotify;
  void *unusedLocateHandle;
  void *unusedLocateDevicePath;
  void *unusedInstallConfigurationTable;

  Status (*loadImage)(uint8_t bootPolicy, Handle parent, const void *devicePath, const void *source,
                      uint64_t sourceSize, Handle *image);
  Status (*startImage)(Handle image, uint64_t *exitDataSize, char16_t **exitData);
  void *unusedExit;
  void *unusedUnloadImage;
  Status (*exitBootServices)(Handle image, uint64_t mapKey);

  void *unusedGetNextMonotonicCount;
  void *unusedStall;
  Status (*setWatchdogTimer)(uint64_t timeout, uint64_t code, uint64_t dataSize, char16_t *data);

  void *unusedConnectController;
  void *unusedDisconnectController;

  void *unusedOpenProtocol;
  void *unusedCloseProtocol;
  void *unusedOpenProtocolInformation;

  void *unusedProtocolsPerHandle;
  void *unusedLocateHandleBuffer;
  Status (*locateProtocol)(const Guid *protocol, void *registration, void **interface);
};

struct RuntimeServices {
  TableHeader header;

  void *unusedGetTime;
  void *unusedSetTime;
  void *unusedGetWakeupTime;
  void *unusedSetWakeupTime;

  void *unusedSetVirtualAddressMap;
  void *unusedConvertPointer;

  Status (*getVariable)(const char16_t *name, const Guid *vendor, uint32_t *attributes,
                        uint64_t *size, void *data);
  void *unusedGetNextVariableName;
  Status (*setVariable)(const char16_t *name, const Guid *vendor, uint32_t attributes,
                        uint64_t size, const void *data);
};

struct ConfigurationTable {
  Guid vendorGuid;
  void *vendorTable;
};

struct SystemTable {
  TableHeader header;

  char16_t *firmwareVendor;
  uint32_t firmwareRevision;

  Handle consoleInHandle;
  void *consoleIn;
  Handle consoleOutHandle;
  SimpleTextOutputProtocol *consoleOut;
  Handle standardErrorHandle;
  SimpleTextOutputProtocol *standardError;

  RuntimeServices *runtimeServices;
  BootServices *bootServices;

  uint64_t configurationTableEntries;
  ConfigurationTable *configurationTable;
};

struct LoadedImageProtocol {
  uint32_t revision;
  Handle parentHandle;
  SystemTable *systemTable;
  Handle deviceHandle;
  void *filePath;
  void *reserved;
  uint32_t loadOptionsSize;
  void *loadOptions;
  void *imageBase;
  uint64_t imageSize;
  MemoryType imageCodeType;
  MemoryType imageDataType;
  void *unusedUnload;
};

// A device path is a sequence of these headers, each followed by its own data and `length` bytes
// long in all, ending with a node of type kEndDevicePath. The length is unaligned.
struct DevicePathNode {
  uint8_t type;
  uint8_t subType;
  uint8_t length[2];
};

constexpr uint8_t kMediaDevicePath = 4;
constexpr uint8_t kEndDevicePath = 0x7f;
constexpr uint8_t kEndEntireDevicePath = 0xff;

// A media node naming a partition: its number, start and size in blocks, a signature, the
// partition table's format and the signature's kind. A GPT partition's signature is its unique
// GUID, in the byte order the entry stores it. Unaligned, so read by offset.
constexpr uint8_t kHardDriveSubType = 1;
constexpr uint64_t kHardDriveSignature = 24;
constexpr uint64_t kHardDriveSignatureType = 41;
constexpr uint8_t kGuidSignature = 2;

// A media node naming a file by a NUL-terminated UCS-2 path. A path may be split across several.
constexpr uint8_t kFilePathSubType = 4;

constexpr uint64_t kFileModeRead = 1;
constexpr uint64_t kFileModeWrite = 2;
constexpr uint64_t kFileModeCreate = uint64_t{1} << 63;

struct FileProtocol {
  uint64_t revision;
  Status (*open)(FileProtocol *self, FileProtocol **result, const char16_t *name, uint64_t mode,
                 uint64_t attributes);
  Status (*close)(FileProtocol *self);
  void *unusedDelete;
  Status (*read)(FileProtocol *self, uint64_t *size, void *buffer);
  Status (*write)(FileProtocol *self, uint64_t *size, const void *buffer);
  void *unusedGetPosition;
  Status (*setPosition)(FileProtocol *self, uint64_t position);
  Status (*getInfo)(FileProtocol *self, const Guid *type, uint64_t *size, void *buffer);
  void *unusedSetInfo;
  Status (*flush)(FileProtocol *self);
};

struct SimpleFileSystemProtocol {
  uint64_t revision;
  Status (*openVolume)(SimpleFileSystemProtocol *self, FileProtocol **root);
};

// Only the fixed part's length matters: the loader reads fileSize and nothing after it, but the
// firmware sizes its reply to include the name, so the buffer must be larger than this.
struct Time {
  uint16_t year;
  uint8_t month;
  uint8_t day;
  uint8_t hour;
  uint8_t minute;
  uint8_t second;
  uint8_t pad1;
  uint32_t nanosecond;
  int16_t timeZone;
  uint8_t daylight;
  uint8_t pad2;
};

struct FileInfo {
  uint64_t size;
  uint64_t fileSize;
  uint64_t physicalSize;
  Time createTime;
  Time lastAccessTime;
  Time modificationTime;
  uint64_t attribute;
  char16_t fileName[1];
};

struct PixelBitmask {
  uint32_t redMask;
  uint32_t greenMask;
  uint32_t blueMask;
  uint32_t reservedMask;
};

struct GraphicsOutputModeInformation {
  uint32_t version;
  uint32_t horizontalResolution;
  uint32_t verticalResolution;
  uint32_t pixelFormat;
  PixelBitmask pixelInformation;
  uint32_t pixelsPerScanLine;
};

struct GraphicsOutputMode {
  uint32_t maxMode;
  uint32_t mode;
  GraphicsOutputModeInformation *info;
  uint64_t sizeOfInfo;
  PhysicalAddress frameBufferBase;
  uint64_t frameBufferSize;
};

struct GraphicsOutputProtocol {
  Status (*queryMode)(GraphicsOutputProtocol *self, uint32_t mode, uint64_t *size,
                      GraphicsOutputModeInformation **info);
  Status (*setMode)(GraphicsOutputProtocol *self, uint32_t mode);
  void *unusedBlt;
  GraphicsOutputMode *mode;
};
// The network boot protocol. A loader the firmware fetched over PXE finds this on its device
// handle in place of a file system, already started and configured by the DHCP exchange that
// found it. Its UDP calls carry the loader's own TFTP client, its TFTP client is the fallback, and
// its record of that exchange names the server.
constexpr Guid kPxeBaseCodeProtocol{
    0x03c4e603, 0xac28, 0x11d3, {0x9a, 0x2d, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

constexpr Status kTftpError = kError | 23;

struct IpAddress {
  uint32_t address[4];
};

// A DHCPv4 packet as the firmware recorded it. The union in the specification is 1472 bytes, and
// options continue past the fixed part.
struct PxePacket {
  uint8_t opcode;
  uint8_t hardwareType;
  uint8_t hardwareAddressLength;
  uint8_t hops;
  uint32_t identifier;
  uint16_t seconds;
  uint16_t flags;
  uint8_t clientAddress[4];
  uint8_t yourAddress[4];
  uint8_t serverAddress[4];
  uint8_t gatewayAddress[4];
  uint8_t hardwareAddress[16];
  uint8_t serverName[64];
  uint8_t bootFile[128];
  uint32_t magic;
  uint8_t options[1472 - 240];
};
static_assert(sizeof(PxePacket) == 1472);

struct PxeBaseCodeMode {
  uint8_t started;
  uint8_t ipv6Available;
  uint8_t ipv6Supported;
  uint8_t usingIpv6;
  uint8_t bisSupported;
  uint8_t bisDetected;
  uint8_t autoArp;
  uint8_t sendGuid;
  uint8_t dhcpDiscoverValid;
  uint8_t dhcpAckReceived;
  uint8_t proxyOfferReceived;
  uint8_t pxeDiscoverValid;
  uint8_t pxeReplyReceived;
  uint8_t pxeBisReplyReceived;
  uint8_t icmpErrorReceived;
  uint8_t tftpErrorReceived;
  uint8_t makeCallbacks;
  uint8_t ttl;
  uint8_t tos;
  IpAddress stationIp;
  IpAddress subnetMask;
  PxePacket dhcpDiscover;
  PxePacket dhcpAck;
  PxePacket proxyOffer;
  PxePacket pxeDiscover;
  PxePacket pxeReply;
  // More follows, none of it used.
};

// UdpRead accepts a datagram from any source port, which is how a TFTP server's reply names the
// port the rest of the transfer uses.
constexpr uint16_t kUdpAnySourcePort = 0x0002;

enum class TftpOperation : uint32_t {
  kGetFileSize = 1,
  kReadFile = 2,
};

struct PxeBaseCodeProtocol {
  uint64_t revision;
  void *unusedStart;
  void *unusedStop;
  void *unusedDhcp;
  void *unusedDiscover;
  Status (*mtftp)(PxeBaseCodeProtocol *self, TftpOperation operation, void *buffer,
                  uint8_t overwrite, uint64_t *bufferSize, uint64_t *blockSize,
                  const IpAddress *server, const uint8_t *fileName, void *info,
                  uint8_t dontUseBuffer);
  Status (*udpWrite)(PxeBaseCodeProtocol *self, uint16_t flags, const IpAddress *destination,
                     uint16_t *destinationPort, const IpAddress *gateway, IpAddress *source,
                     uint16_t *sourcePort, uint64_t *headerSize, void *header, uint64_t *bufferSize,
                     const void *buffer);
  Status (*udpRead)(PxeBaseCodeProtocol *self, uint16_t flags, IpAddress *destination,
                    uint16_t *destinationPort, IpAddress *source, uint16_t *sourcePort,
                    uint64_t *headerSize, void *header, uint64_t *bufferSize, void *buffer);
  void *unusedSetIpFilter;
  void *unusedArp;
  void *unusedSetParameters;
  void *unusedSetStationIp;
  void *unusedSetPackets;
  PxeBaseCodeMode *mode;
};
} // namespace desktop::efi
