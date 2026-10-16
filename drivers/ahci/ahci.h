/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AHCI register and memory layout
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::ahci {
constexpr size_t kPageSize = 0x1000;

// Generic host control, at the start of the register window.
constexpr size_t kHostCapabilities = 0x00;
constexpr size_t kHostControl = 0x04;
constexpr size_t kHostInterruptStatus = 0x08;
constexpr size_t kHostPortsImplemented = 0x0c;
constexpr size_t kHostVersion = 0x10;
constexpr size_t kHostCapabilities2 = 0x24;
constexpr size_t kHostHandoff = 0x28;

constexpr uint32_t kCapabilitySlotsShift = 8;
constexpr uint32_t kCapabilitySlotsMask = 0x1f;
constexpr uint32_t kCapabilitySpeedShift = 20;
constexpr uint32_t kCapabilitySpeedMask = 0xf;
constexpr uint32_t kCapabilityStaggeredSpinUp = 1u << 27;
constexpr uint32_t kCapability64Bit = 1u << 31;

constexpr uint32_t kControlReset = 1u << 0;
constexpr uint32_t kControlInterruptEnable = 1u << 1;
constexpr uint32_t kControlAhciEnable = 1u << 31;

constexpr uint32_t kCapability2Handoff = 1u << 0;
constexpr uint32_t kHandoffBiosOwned = 1u << 0;
constexpr uint32_t kHandoffOsOwned = 1u << 1;
constexpr uint32_t kHandoffBusy = 1u << 4;

// Port registers, thirty-two of them from 0x100 at 0x80 apart.
constexpr size_t kPortBase = 0x100;
constexpr size_t kPortStride = 0x80;
constexpr unsigned kMaximumPorts = 32;

constexpr size_t kPortCommandList = 0x00;
constexpr size_t kPortCommandListUpper = 0x04;
constexpr size_t kPortFisBase = 0x08;
constexpr size_t kPortFisBaseUpper = 0x0c;
constexpr size_t kPortInterruptStatus = 0x10;
constexpr size_t kPortInterruptEnable = 0x14;
constexpr size_t kPortCommand = 0x18;
constexpr size_t kPortTaskFile = 0x20;
constexpr size_t kPortSignature = 0x24;
constexpr size_t kPortSataStatus = 0x28;
constexpr size_t kPortSataError = 0x30;
constexpr size_t kPortCommandIssue = 0x38;

constexpr uint32_t kPortCommandStart = 1u << 0;
constexpr uint32_t kPortCommandSpinUp = 1u << 1;
constexpr uint32_t kPortCommandPowerOn = 1u << 2;
constexpr uint32_t kPortCommandFisEnable = 1u << 4;
constexpr uint32_t kPortCommandFisRunning = 1u << 14;
constexpr uint32_t kPortCommandListRunning = 1u << 15;

// The interrupts a command's completion or failure raises. Nothing else is enabled: this driver
// issues one non-queued command at a time and only needs to know when it ends, not which frames
// arrived.
constexpr uint32_t kPortInterruptDeviceToHost = 1u << 0;
constexpr uint32_t kPortInterruptPioSetup = 1u << 1;
constexpr uint32_t kPortInterruptDmaSetup = 1u << 2;
constexpr uint32_t kPortInterruptSetDeviceBits = 1u << 3;
constexpr uint32_t kPortInterruptOverflow = 1u << 24;
constexpr uint32_t kPortInterruptInterfaceFatal = 1u << 27;
constexpr uint32_t kPortInterruptHostBusData = 1u << 28;
constexpr uint32_t kPortInterruptHostBusFatal = 1u << 29;
constexpr uint32_t kPortInterruptTaskFileError = 1u << 30;

// Every bit that means a command ended, successfully or not.
constexpr uint32_t kPortInterruptEnabled =
    kPortInterruptDeviceToHost | kPortInterruptPioSetup | kPortInterruptDmaSetup |
    kPortInterruptSetDeviceBits | kPortInterruptOverflow | kPortInterruptInterfaceFatal |
    kPortInterruptHostBusData | kPortInterruptHostBusFatal | kPortInterruptTaskFileError;

// The subset requiring a port restart before the next command.
constexpr uint32_t kPortInterruptFatal = kPortInterruptInterfaceFatal | kPortInterruptHostBusData |
                                         kPortInterruptHostBusFatal | kPortInterruptTaskFileError;

// The task file status bits read, which are ATA's rather than AHCI's.
constexpr uint32_t kTaskFileError = 1u << 0;
constexpr uint32_t kTaskFileDataRequest = 1u << 3;
constexpr uint32_t kTaskFileBusy = 1u << 7;
constexpr uint32_t kTaskFileErrorShift = 8;

// PxSSTS: a device is present and communicating when detection reads 3 and power management reads
// anything but "not present".
constexpr uint32_t kSataStatusDetectionMask = 0xf;
constexpr uint32_t kSataStatusDetectionNegotiating = 1;
constexpr uint32_t kSataStatusDetectionPresent = 3;
constexpr uint32_t kSataStatusSpeedShift = 4;
constexpr uint32_t kSataStatusSpeedMask = 0xf;
constexpr uint32_t kSataStatusPowerShift = 8;
constexpr uint32_t kSataStatusPowerMask = 0xf;
constexpr uint32_t kSataStatusPowerActive = 1;

// What a port's first frame reports as attached.
constexpr uint32_t kSignatureAta = 0x00000101;
constexpr uint32_t kSignatureAtapi = 0xeb140101;
constexpr uint32_t kSignatureEnclosure = 0xc33c0101;
constexpr uint32_t kSignaturePortMultiplier = 0x96690101;

// One command list entry: the command table's address and the command's shape. The device reads
// this, so the layout is the specification's.
struct CommandHeader {
  uint32_t flags;
  uint32_t transferred;
  uint32_t table;
  uint32_t tableUpper;
  uint32_t reserved[4];
} __attribute__((packed));

static_assert(sizeof(CommandHeader) == 32);

constexpr uint32_t kCommandFisLengthMask = 0x1f;
constexpr uint32_t kCommandWrite = 1u << 6;
constexpr unsigned kCommandRegionShift = 16;

// One scatter/gather entry. The byte count is stored minus one and must be even.
struct RegionDescriptor {
  uint32_t address;
  uint32_t addressUpper;
  uint32_t reserved;
  uint32_t control;
} __attribute__((packed));

static_assert(sizeof(RegionDescriptor) == 16);

constexpr uint32_t kRegionInterrupt = 1u << 31;
constexpr uint32_t kRegionByteCountMask = 0x3fffff;
constexpr size_t kRegionMaximum = 0x400000;

// The layout of each port's page: 32 command headers, the received-frame area, and the one command
// table. The command list must be 1 KB-aligned, received frames 256-byte-aligned and the command
// table 128-byte-aligned, each clearing the next; the assertions below check this.
constexpr size_t kCommandListOffset = 0x000;
constexpr size_t kCommandListSize = 0x400;
constexpr size_t kReceivedFisOffset = 0x400;
constexpr size_t kReceivedFisSize = 0x100;
constexpr size_t kCommandTableOffset = 0x500;
constexpr size_t kCommandTableSize = 0x80;
constexpr size_t kRegionTableOffset = kCommandTableOffset + kCommandTableSize;

static_assert(kCommandListOffset % 1024 == 0);
static_assert(kReceivedFisOffset % 256 == 0);
static_assert(kCommandTableOffset % 128 == 0);
static_assert(kCommandListOffset + kCommandListSize <= kReceivedFisOffset);
static_assert(kReceivedFisOffset + kReceivedFisSize <= kCommandTableOffset);
static_assert(kRegionTableOffset + sizeof(RegionDescriptor) <= kPageSize);

// The only slot this driver uses. AHCI allows 32, but a non-queued command owns the task file
// registers while it runs, so only one can be outstanding; more would need queued commands, which
// are not implemented.
constexpr unsigned kCommandSlot = 0;

// A host-to-device register frame, which is what a command is.
constexpr uint8_t kFisHostToDevice = 0x27;
constexpr uint8_t kFisCommandBit = 0x80;
constexpr size_t kFisLength = 20;
} // namespace desktop::ahci
