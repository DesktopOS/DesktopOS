/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the GPU's firmware and its driver share
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <cstddef>
#include <cstdint>

// What the firmware of a Mac's GPU reads and writes in memory, as version 13.5 has it for an M1
// Pro. Names follow Asahi's, whose `unk` is `unknown` here: what such a field holds is what the
// firmware was seen to need. Fields that are only ever zero are left out as `reserved`.
namespace desktop::apple_gpu::firmware {
// The firmware's structures are packed where it is a 64-bit value that is out of place, and nowhere
// else.
using Long [[gnu::aligned(1)]] = uint64_t;

// An address in the upper half of the address space, where the firmware and the driver keep what
// they share, or zero.
using Address = Long;

// The endpoints of the firmware, and what is said on them. The kind is the top 16 bits.
constexpr uint32_t kControlEndpoint = 0x20;
constexpr uint32_t kDoorbellEndpoint = 0x21;
constexpr uint64_t kMessageStart = uint64_t{0x81} << 48;
constexpr uint64_t kMessageStartMask = (uint64_t{1} << 44) - 1;
constexpr uint64_t kMessageReceived = uint64_t{0x42} << 48;
constexpr uint64_t kDoorbell = uint64_t{0x83} << 48;
constexpr uint64_t kDoorbellFlush = uint64_t{0x84} << 48;

// Which doorbell: a pipe's, of `priority` from zero, or one of these.
constexpr uint64_t kDoorbellKick = 0x10;
constexpr uint64_t kDoorbellControl = 0x11;
constexpr uint64_t pipeDoorbell(uint32_t pipe, uint32_t priority) {
  return pipe | (uint64_t{priority} << 2);
}

// A channel: messages in a ring, and where each side is in it. `state` is a ChannelState, and
// for cache flushes a FlushState.
struct ChannelRing {
  Address state;
  Address ring;
};

struct ChannelState {
  uint32_t readAt;
  uint8_t reserved0[0x1c];
  uint32_t writeAt;
  uint8_t reserved1[0xc];
};
static_assert(sizeof(ChannelState) == 0x30);

struct FlushState {
  uint32_t readAt;
  uint8_t reserved0[0xc];
  uint32_t writeAt;
  uint8_t reserved1[0xc];
};
static_assert(sizeof(FlushState) == 0x20);

enum class Pipe : uint32_t { kVertex = 0, kFragment = 1, kCompute = 2 };
constexpr size_t kPipes = 3;
constexpr size_t kPriorities = 4;

// Has the firmware run a queue up to `writeAt`.
struct RunQueue {
  Pipe pipe;
  Address queue;
  uint32_t writeAt;
  uint32_t eventSlot;
  uint8_t isNew;
  uint8_t reserved[0x1b];
};
static_assert(sizeof(RunQueue) == 0x30);

// What is asked of the firmware apart from work.
enum class Control : uint32_t {
  kGrowDone = 0x0e,
  kRecover = 0x0f,
  kDestroyContext = 0x18,
  kInitialize = 0x1a,
};
struct ControlMessage {
  Control kind;
  union {
    uint8_t bytes[0x2c];

    // Answers Event::kGrow.
    struct {
      uint32_t unknown4; // 1
      uint32_t bufferSlot;
      uint32_t spaceSlot;
      uint32_t counter;
      uint32_t subpipe;
      Long haltCount;
    } grow;

    // Lets a queue go on after Event::kQueueError.
    struct {
      uint32_t pipe;
      Address queue;
      uint32_t eventValue;
    } recover;

    // Forgets a context, whose first bytes it has to be given, and writes back and drops all that
    // the firmware has cached. With 0xff for both of the first two it does only the latter.
    struct {
      uint32_t unknown4;
      uint8_t byte23;
      uint8_t unknownC[4];
      uint8_t unknown10[4];
      uint8_t byte0;
      uint8_t byte1;
      uint8_t byte4;
      Address context;
    } destroy;
  };
};
static_assert(sizeof(ControlMessage) == 0x30);

// Has the firmware write back and drop all it has cached, and nothing else.
inline ControlMessage dropCache() {
  ControlMessage message{.kind = Control::kDestroyContext, .bytes = {}};
  message.destroy.byte0 = 0xff;
  message.destroy.byte1 = 0xff;
  return message;
}

// Has the firmware let go of what it has cached of a range that is about to be unmapped.
struct FlushMessage {
  Long address;
  uint32_t unknown8;
  uint32_t slot;
  uint16_t pages;
  uint16_t unknown12; // 2
};
static_assert(sizeof(FlushMessage) == 0x14);

// What the firmware says has happened.
enum class Event : uint32_t {
  kFault = 0,
  kCompleted = 1,
  kTimeout = 4,
  kGrow = 7,
  kQueueError = 8,
};
constexpr uint32_t kEventSlots = 128;
struct EventMessage {
  Event kind;
  union {
    uint8_t bytes[0x34];
    struct {
      uint32_t slots[kEventSlots / 32];
    } completed;
    struct {
      uint32_t counter;
      uint32_t unknown8;
      int32_t eventSlot;
    } timeout;
    struct {
      uint32_t spaceSlot;
      uint32_t bufferSlot;
      uint32_t counter;
    } grow;
    struct {
      uint32_t error;
      uint32_t pipe;
      uint32_t eventSlot;
      uint32_t eventValue;
    } queueError;
  };
};
static_assert(sizeof(EventMessage) == 0x38);

// The firmware's log: an entry in one of six rings, from the least to the most severe, says which
// of the ring's texts is the line.
constexpr size_t kLogLevels = 6;
constexpr uint32_t kLogEntry = 2;
constexpr uint32_t kLogText = 3;
struct LogEntry {
  uint32_t kind;
  uint32_t reserved0;
  Long index;
  uint8_t reserved1[0x28];
};
static_assert(sizeof(LogEntry) == 0x38);

struct LogText {
  uint32_t kind;
  uint32_t sequence;
  Long time;
  char text[0xc8];
};
static_assert(sizeof(LogText) == 0xd8);

struct TraceEntry {
  uint32_t kind;
  Long time;
  Long arguments[4];
  uint8_t code;
  uint8_t channel;
  uint8_t reserved;
  uint8_t thread;
  Long unknownFlag;
};
static_assert(sizeof(TraceEntry) == 0x38);

// What the firmware measures as it runs.
struct StatisticMessage {
  uint32_t kind;
  uint8_t bytes[0x3c];
};
static_assert(sizeof(StatisticMessage) == 0x40);

// What both sides look at while the GPU is stopped for a fault.
struct Status {
  ChannelRing flushes; // FlushMessage
  uint64_t haltCount;
  uint8_t reserved0[8];
  uint32_t halted;
  uint8_t reserved1[0xc];
  uint32_t resume;
  uint8_t reserved2[0xc];
  uint8_t unknown40[0x40];
};
static_assert(sizeof(Status) == 0x80);

// Work that is not done, as the firmware writes it down for a fault.
struct Pending {
  uint32_t info;
  uint32_t value;

  bool valid() const { return info & 1; }
  uint32_t eventSlot() const { return (info >> 4) & 0x7f; }
};

// The tables the boot loader works out for this machine: its clocks, its voltages and how much
// power the GPU may take (`hw-cal-a`, `hw-cal-b`, `globals`). The driver copies each and writes to
// none but the fields named here.
constexpr size_t kPowerTableSize = 0x421c;

struct RegisterMapping {
  Long physical;
  Long address;
  uint32_t size;
  uint32_t elementSize;
  Long writable;
};
constexpr size_t kRegisterMappings = 0x19;

struct MachineTable {
  uint8_t machine0[0x640];
  RegisterMapping registers[kRegisterMappings];
  Long sharedSram;
  uint32_t chip;
  uint8_t machine1[0x10c];
  Long spaces; // the physical address of the table of address spaces
  uint8_t machine2[0xe04];
};
static_assert(offsetof(MachineTable, chip) == 2408);
static_assert(offsetof(MachineTable, spaces) == 2680);
static_assert(sizeof(MachineTable) == 0x1884);

// A shader that reads where nothing is mapped reads zeros, and what it writes there is dropped.
constexpr uint32_t kSoftFaults = 0xb;

struct Globals {
  uint8_t machine0[0x8974];
  uint32_t pendingSubmissions;
  uint8_t machine1[0x8660];
  uint32_t faultControl; // kSoftFaults, or zero
  uint8_t machine2[0x1c0];
  uint32_t idleOffDelay; // in milliseconds
  uint8_t machine3[8];
  Pending pending[0x100];
  uint8_t machine4[0x9ec];
};
static_assert(offsetof(Globals, pendingSubmissions) == 35188);
static_assert(offsetof(Globals, faultControl) == 69592);
static_assert(offsetof(Globals, idleOffDelay) == 70044);
static_assert(offsetof(Globals, pending) == 70056);
static_assert(sizeof(Globals) == 0x12394);

// What the firmware counts for each kind of work.
constexpr size_t kVertexStatistics = 0x3004;
constexpr size_t kComputeStatistics = 0x3000;
struct FragmentStatistics {
  uint8_t unknown0[0x108];
  int32_t currentStamp; // -1
  uint8_t unknown1[0x14];
  int32_t unknownSlot; // -1
  uint8_t unknown2[0x1000];
};
static_assert(sizeof(FragmentStatistics) == 0x1124);

// Where everything is.
struct Runtime {
  ChannelRing pipes[kPriorities][kPipes];
  ChannelRing control;
  ChannelRing events;
  ChannelRing log;
  ChannelRing trace;
  ChannelRing statistics;
  uint8_t reserved0[0x50];
  Long unknown160;
  Long unknown168;
  Address vertexStatistics;
  Address fragmentStatistics;
  Address computeStatistics;
  Address powerTable;
  Address unknown190; // 0x80 bytes
  Address unknown198; // 0xc0 bytes
  Address machineTable;
  Address machineTableAgain;
  Address logTexts;
  Address unknown1B8; // 0x1000 bytes
  Address unknown1C0; // 0x300 bytes
  Address unknown1C8; // 0x1000 bytes
  uint32_t unknown1D0;
  uint32_t unknown1D4;
  uint8_t unknown1D8[0x3c];
  Long bufferControlForGpu;
  Long bufferControl;
  uint8_t reserved1[0x5c];
  uint8_t scratch0[0x68b8];
  uint32_t unknown6B38; // 0xff
  uint8_t scratch1[0x84];
};
static_assert(sizeof(Runtime) == 0x6bc0);

// How the tables of addresses are laid out.
struct TableLevel {
  uint8_t unknown0; // 8
  uint8_t unknown1; // 14
  uint8_t unknown2; // 14
  uint8_t shift;
  uint16_t entries;
  uint16_t unknown6; // 0x4000
  Long unknown8;     // 1
  Long addressMask;
  Long indexMask;
};
static_assert(sizeof(TableLevel) == 0x20);

// What the firmware is started with.
struct Start {
  uint16_t version[4];
  Address unknown8; // 0x4000 bytes
  uint32_t unknown10;
  uint32_t unknown14;
  Address runtime;
  Address globals;
  Address status;
  uint16_t pageSize;
  uint8_t pageShift;
  uint8_t levels;
  TableLevel level[3];
  uint8_t reserved[0x14];
  uint32_t hostMapped; // 1
  uint8_t unknownAC[0x10];
};
static_assert(sizeof(Start) == 0xbc);
constexpr uint16_t kVersion[4] = {0x6ba0, 0x1f28, 0x601, 0xb0};
} // namespace desktop::apple_gpu::firmware
