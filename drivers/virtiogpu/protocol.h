/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio GPU commands
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

// What the device reads and writes, exactly as the specification lays it out. Packed because their
// shape is fixed by the device on the other side and not by this compiler, and separate from the
// driver for the reason services/filesystem/fat.cpp is separate from the code that awaits: the byte
// layout is one thing to get right and the sequence of operations is another.
namespace desktop::virtiogpu {

// Commands. Only the 2D ones are here: 3D needs a rendering context and a command stream, which is
// a different device to drive and not one a console needs.
constexpr uint32_t kCmdGetDisplayInfo = 0x0100;
constexpr uint32_t kCmdResourceCreate2d = 0x0101;
constexpr uint32_t kCmdResourceUnref = 0x0102;
constexpr uint32_t kCmdSetScanout = 0x0103;
constexpr uint32_t kCmdResourceFlush = 0x0104;
constexpr uint32_t kCmdTransferToHost2d = 0x0105;
constexpr uint32_t kCmdResourceAttachBacking = 0x0106;

// Answers. Everything below kRespErrorUnspecified is a success, which is how a driver tells the two
// apart without knowing every code either kind can be.
constexpr uint32_t kRespOkNoData = 0x1100;
constexpr uint32_t kRespOkDisplayInfo = 0x1101;
constexpr uint32_t kRespErrorUnspecified = 0x1200;

// Little-endian 0xXXRRGGBB, which is what <drivers/display.capnp> promises and what QEMU's own
// surface is: blue in the lowest byte, and a top byte the device ignores.
constexpr uint32_t kFormatB8G8R8X8 = 2;

// What the device puts in eventsRead to say its configuration now reads differently. The only one
// the specification defines: a display was added, removed or resized, and the answer to
// get-display-info has changed.
constexpr uint32_t kEventDisplay = 1 << 0;

// The most scanouts the protocol allows, which is the length of the array a display info answer
// carries whatever the device actually has.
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

// The device's own configuration space, which begins after the transport's registers.
struct Configuration {
  uint32_t eventsRead;
  uint32_t eventsClear;
  uint32_t scanoutCount;
  uint32_t reserved;
} __attribute__((packed));

inline bool succeeded(uint32_t type) { return type < kRespErrorUnspecified; }
} // namespace desktop::virtiogpu
