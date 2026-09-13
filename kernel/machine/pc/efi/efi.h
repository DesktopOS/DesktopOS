/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   UEFI interfaces used by the boot loader
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include <stdint.h>

// Only what kernel/machine/pc/efi/loader.cpp calls, transcribed from the UEFI specification rather
// than taken from edk2: the loader uses nine boot services and four protocols, and a submodule of
// firmware headers to declare them would be more to keep current than to write.
//
// Every table below is a firmware-owned structure at a fixed layout, so a member this loader does
// not use still has to occupy its place. Those are declared `void *Unused<n>` -- one per entry, not
// one per run, so that adding a call means renaming a field rather than counting offsets again.
//
// This file is compiled for x86_64-unknown-windows-msvc, where the default calling convention is
// already the one UEFI specifies, so no function pointer here needs an attribute.
namespace desktop::efi {

using Status = uint64_t;
using Handle = void *;
using PhysicalAddress = uint64_t;

constexpr Status kSuccess = 0;

// The high bit of a status marks an error, which is why these are not small integers.
constexpr Status kError = uint64_t{1} << 63;
constexpr Status kInvalidParameter = kError | 2;
constexpr Status kUnsupported = kError | 3;
constexpr Status kBufferTooSmall = kError | 5;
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
constexpr Guid kFileInfo{
    0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid kGraphicsOutputProtocol{
    0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};

// UEFI 2.10's memory attribute protocol, and the two attributes that stop a kernel image running.
// Firmware that implements a memory protection policy makes loader data non-executable and loader
// code read only; this kernel needs one span that is both, because its first instructions write
// the page tables it is about to load. Absent on firmware that protects nothing, which is every
// version of OVMF this tree has been tested against.
constexpr Guid kMemoryAttributeProtocol{
    0xf4560cf6, 0x40ec, 0x4b4a, {0xa1, 0x92, 0xbf, 0x1d, 0x57, 0xd0, 0xb1, 0x89}};

constexpr uint64_t kMemoryReadOnly = 0x20000;
constexpr uint64_t kMemoryExecuteProtect = 0x4000;

// The ACPI 2.0 and later table, which is the one with an XSDT in it. The 1.0 GUID is accepted only
// as a fallback, and gives ACPICA a 32-bit RSDT to walk.
constexpr Guid kAcpi20Table{
    0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
constexpr Guid kAcpi10Table{
    0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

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

// Stepped through with the descriptor size GetMemoryMap reports, never with sizeof: the firmware is
// allowed to hand back a longer record than this declares.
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

  void *unusedLoadImage;
  void *unusedStartImage;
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

  void *runtimeServices;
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

constexpr uint64_t kFileModeRead = 1;

struct FileProtocol {
  uint64_t revision;
  Status (*open)(FileProtocol *self, FileProtocol **result, const char16_t *name, uint64_t mode,
                 uint64_t attributes);
  Status (*close)(FileProtocol *self);
  void *unusedDelete;
  Status (*read)(FileProtocol *self, uint64_t *size, void *buffer);
  void *unusedWrite;
  void *unusedGetPosition;
  void *unusedSetPosition;
  Status (*getInfo)(FileProtocol *self, const Guid *type, uint64_t *size, void *buffer);
  void *unusedSetInfo;
  void *unusedFlush;
};

struct SimpleFileSystemProtocol {
  uint64_t revision;
  Status (*openVolume)(SimpleFileSystemProtocol *self, FileProtocol **root);
};

// Only the length of the fixed part matters: the loader reads fileSize and nothing after it, but
// the firmware sizes its answer to include the name, so the buffer has to be bigger than this.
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

struct MemoryAttributeProtocol {
  Status (*getMemoryAttributes)(MemoryAttributeProtocol *self, PhysicalAddress address,
                                uint64_t length, uint64_t *attributes);
  Status (*setMemoryAttributes)(MemoryAttributeProtocol *self, PhysicalAddress address,
                                uint64_t length, uint64_t attributes);
  Status (*clearMemoryAttributes)(MemoryAttributeProtocol *self, PhysicalAddress address,
                                  uint64_t length, uint64_t attributes);
};

struct GraphicsOutputProtocol {
  Status (*queryMode)(GraphicsOutputProtocol *self, uint32_t mode, uint64_t *size,
                      GraphicsOutputModeInformation **info);
  Status (*setMode)(GraphicsOutputProtocol *self, uint32_t mode);
  void *unusedBlt;
  GraphicsOutputMode *mode;
};
} // namespace desktop::efi
