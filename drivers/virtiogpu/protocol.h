/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio GPU commands
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

// The device's structures, exactly as the specification lays them out. Packed, since the device
// fixes their shape, and separate from the driver as services/fatfs/fat.cpp is separate from the
// code that awaits: the byte layout and the sequence of operations are separate concerns.
namespace desktop::virtiogpu {

constexpr unsigned kFeatureVirgl = 0;
constexpr unsigned kFeatureEdid = 1;
constexpr unsigned kFeatureResourceBlob = 3;
constexpr unsigned kFeatureContextInit = 4;

constexpr uint32_t kFlagFence = 1 << 0;
constexpr uint32_t kFlagRingIndex = 1 << 1;

// Commands.
constexpr uint32_t kCmdGetDisplayInfo = 0x0100;
constexpr uint32_t kCmdResourceCreate2d = 0x0101;
constexpr uint32_t kCmdResourceUnref = 0x0102;
constexpr uint32_t kCmdSetScanout = 0x0103;
constexpr uint32_t kCmdResourceFlush = 0x0104;
constexpr uint32_t kCmdTransferToHost2d = 0x0105;
constexpr uint32_t kCmdResourceAttachBacking = 0x0106;
constexpr uint32_t kCmdGetCapsetInfo = 0x0108;
constexpr uint32_t kCmdGetCapset = 0x0109;
constexpr uint32_t kCmdGetEdid = 0x010a;
constexpr uint32_t kCmdResourceCreateBlob = 0x010c;
constexpr uint32_t kCmdSetScanoutBlob = 0x010d;
constexpr uint32_t kCmdContextCreate = 0x0200;
constexpr uint32_t kCmdContextDestroy = 0x0201;
constexpr uint32_t kCmdContextAttachResource = 0x0202;
constexpr uint32_t kCmdContextDetachResource = 0x0203;
constexpr uint32_t kCmdSubmit3d = 0x0207;
constexpr uint32_t kCmdResourceMapBlob = 0x0208;
constexpr uint32_t kCmdResourceUnmapBlob = 0x0209;

// Responses. Everything below kRespErrorUnspecified is a success, so success can be recognized
// without knowing every code.
constexpr uint32_t kRespOkNoData = 0x1100;
constexpr uint32_t kRespOkDisplayInfo = 0x1101;
constexpr uint32_t kRespOkCapsetInfo = 0x1102;
constexpr uint32_t kRespOkCapset = 0x1103;
constexpr uint32_t kRespOkEdid = 0x1104;
constexpr uint32_t kRespOkMapInfo = 0x1106;
constexpr uint32_t kRespErrorUnspecified = 0x1200;

constexpr uint32_t kCapsetVenus = 4;
constexpr uint32_t kSharedMemoryHostVisible = 1;

constexpr uint32_t kBlobMemoryGuest = 1;
constexpr uint32_t kBlobMemoryHost3d = 2;
constexpr uint32_t kBlobMemoryHost3dGuest = 3;
constexpr uint32_t kBlobFlagMappable = 1 << 0;
constexpr uint32_t kBlobFlagShareable = 1 << 1;
constexpr uint32_t kBlobFlagCrossDevice = 1 << 2;

constexpr uint32_t kMapCacheMask = 0xf;
constexpr uint32_t kMapCacheNone = 0;
constexpr uint32_t kMapCacheCached = 1;
constexpr uint32_t kMapCacheUncached = 2;
constexpr uint32_t kMapCacheWriteCombining = 3;

// Little-endian 0xXXRRGGBB, as <drivers/display.capnp> specifies and QEMU's surface uses: blue in
// the lowest byte, top byte ignored by the device; and the same with alpha on top.
constexpr uint32_t kFormatB8G8R8A8 = 1;
constexpr uint32_t kFormatB8G8R8X8 = 2;

// The eventsRead bit signaling a configuration change, the only one the specification defines: a
// display was added, removed or resized, so get-display-info's result has changed.
constexpr uint32_t kEventDisplay = 1 << 0;

// The protocol's maximum number of scanouts, which is the length of the array in a display info
// response regardless of how many the device has.
constexpr uint32_t kMaxScanouts = 16;

struct Header {
  uint32_t type;
  uint32_t flags;
  uint64_t fenceId;
  uint32_t contextId;
  uint8_t ringIndex;
  uint8_t padding[3];
} __attribute__((packed));

struct Rect {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
} __attribute__((packed));

struct DisplayOne {
  Rect rect;
  uint32_t enabled;
  uint32_t flags;
} __attribute__((packed));

struct DisplayInfo {
  Header header;
  DisplayOne displays[kMaxScanouts];
} __attribute__((packed));

struct ResourceCreate2d {
  Header header;
  uint32_t resourceId;
  uint32_t format;
  uint32_t width;
  uint32_t height;
} __attribute__((packed));

struct ResourceUnref {
  Header header;
  uint32_t resourceId;
  uint32_t padding;
} __attribute__((packed));

struct ResourceAttachBacking {
  Header header;
  uint32_t resourceId;
  uint32_t entryCount;
} __attribute__((packed));

struct MemoryEntry {
  uint64_t address;
  uint32_t length;
  uint32_t padding;
} __attribute__((packed));

// Get-EDID, for one scanout, and its answer: up to a kilobyte of EDID, base block first.
struct GetEdid {
  Header header;
  uint32_t scanoutId;
  uint32_t padding;
} __attribute__((packed));

constexpr uint32_t kMaxEdid = 1024;

struct Edid {
  Header header;
  uint32_t size;
  uint32_t padding;
  uint8_t edid[kMaxEdid];
} __attribute__((packed));

struct SetScanout {
  Header header;
  Rect rect;
  uint32_t scanoutId;
  uint32_t resourceId;
} __attribute__((packed));

struct TransferToHost2d {
  Header header;
  Rect rect;
  uint64_t offset;
  uint32_t resourceId;
  uint32_t padding;
} __attribute__((packed));

struct ResourceFlush {
  Header header;
  Rect rect;
  uint32_t resourceId;
  uint32_t padding;
} __attribute__((packed));

struct GetCapsetInfo {
  Header header;
  uint32_t index;
  uint32_t padding;
} __attribute__((packed));

struct CapsetInfo {
  Header header;
  uint32_t id;
  uint32_t maximumVersion;
  uint32_t maximumSize;
  uint32_t padding;
} __attribute__((packed));

struct GetCapset {
  Header header;
  uint32_t id;
  uint32_t version;
} __attribute__((packed));

struct Capset {
  Header header;
  uint8_t data[];
} __attribute__((packed));

struct ContextCreate {
  Header header;
  uint32_t nameLength;
  uint32_t initialization;
  char name[64];
} __attribute__((packed));

struct ContextDestroy {
  Header header;
} __attribute__((packed));

struct ContextResource {
  Header header;
  uint32_t resourceId;
  uint32_t padding;
} __attribute__((packed));

struct ResourceCreateBlob {
  Header header;
  uint32_t resourceId;
  uint32_t memory;
  uint32_t flags;
  uint32_t entryCount;
  uint64_t blobId;
  uint64_t size;
} __attribute__((packed));

struct Submit3d {
  Header header;
  uint32_t size;
  uint32_t padding;
} __attribute__((packed));

struct ResourceMapBlob {
  Header header;
  uint32_t resourceId;
  uint32_t padding;
  uint64_t offset;
} __attribute__((packed));

struct MapInfo {
  Header header;
  uint32_t mapInfo;
  uint32_t padding;
} __attribute__((packed));

struct ResourceUnmapBlob {
  Header header;
  uint32_t resourceId;
  uint32_t padding;
} __attribute__((packed));

struct SetScanoutBlob {
  Header header;
  Rect rect;
  uint32_t scanoutId;
  uint32_t resourceId;
  uint32_t width;
  uint32_t height;
  uint32_t format;
  uint32_t padding;
  uint32_t strides[4];
  uint32_t offsets[4];
} __attribute__((packed));

// The device's configuration space, after the transport's registers.
struct Configuration {
  uint32_t eventsRead;
  uint32_t eventsClear;
  uint32_t scanoutCount;
  uint32_t capsetCount;
  uint32_t blobAlignment;
} __attribute__((packed));

inline bool succeeded(uint32_t type) { return type < kRespErrorUnspecified; }
} // namespace desktop::virtiogpu
