/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot and early initialization (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <arch/boot.h>
#include <cstring>
#include <desktop/types.h>
#include <kernel/boot.h>
#include <kernel/boot_archive.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/device_table.h>
#include <kernel/kernel.h>
#include <kernel/loader.h>
#include <kernel/memory.h>
#include <kernel/pageset.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

namespace desktop::kernel::boot {
// The fixed part of the virt board's memory map: RAM always starts here, and the kernel is linked a
// few megabytes above it. Everything else (RAM size, interrupt controller, timer) comes from the
// devicetree.
constexpr physaddr_t kRamBase = 0x40000000;

// The flattened devicetree header, the only part of the format needed so far. Every field is
// big-endian, so all reads must swap.
struct FdtHeader {
  uint32_t magic;
  uint32_t totalSize;
  uint32_t structureOffset;
  uint32_t stringsOffset;
  uint32_t reservedMemoryOffset;
  uint32_t version;
  uint32_t lastCompatibleVersion;
  uint32_t bootPhysicalCpu;
  uint32_t stringsSize;
  uint32_t structureSize;
} Packed(4);

// Physical memory through start.S's block descriptors, the only way to reach it before the memory
// manager exists. Valid for the first gigabyte of RAM, where anything the firmware left is.
inline const void *physicalToBootVirtual(physaddr_t address) {
  return reinterpret_cast<const void *>(address + kLinkMappingBase);
}

// The physical address of what physicalToBootVirtual returned.
inline physaddr_t bootVirtualToPhysical(const void *address) {
  return reinterpret_cast<uintptr_t>(address) - kLinkMappingBase;
}

// The devicetree, from x0 or where QEMU leaves it, validated; null if neither holds one. Logs where
// it was found. locateDevicetree is the same without the log, for placeKernel, which runs before
// there is anywhere to write it.
const FdtHeader *findDevicetree(uintptr_t fromRegister);
const FdtHeader *locateDevicetree(uintptr_t fromRegister);

// The /memory nodes, and the ranges the firmware reserved. Both fill the caller's array and return
// how many were found, which exceeds `capacity` if they did not fit: a memory map that does not fit
// should be reported, not silently truncated.
size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);

// The boot archive's range, from /chosen. False if the machine was started without one.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range);

// The command line from /chosen. The result points into the blob and is not necessarily terminated;
// the caller must copy it before the tree becomes unreachable. False if there is no command line.
bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length);

// The bytes of /chosen/rng-seed, pointing into the blob. False if the firmware provided none.
bool devicetreeRandomSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length);

// The bytes of /chosen/kaslr-seed, which the firmware provides for choosing the kernel's layout
// (kernel/layout.md), pointing into the blob. False if there is none or it is empty.
bool devicetreeLayoutSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length);

// Every processor's affinity from /cpus, in tree order, which puts the boot processor first.
// Returns the count, which exceeds `capacity` if they did not fit.
size_t devicetreeProcessors(const FdtHeader *fdt, uint64_t *affinities, size_t capacity);

// How to start processors: whether the PSCI conduit is hvc or smc, and the CPU_ON function ID.
// False if the tree describes no PSCI, meaning secondary cores are started some other way.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn);

// The register windows of the node whose compatible list contains `compatible`, in reg order.
// Returns how many were found, or zero if there is no such node.
size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity);

// The interrupt IDs of the node whose compatible list contains `compatible`, converted from its
// interrupts property to GIC numbers.
size_t devicetreeInterrupts(const FdtHeader *fdt, const char *compatible, unsigned *interrupts,
                            size_t capacity);

// Whichever message interrupt controller the PCI host's msi-map refers to, and for an ITS, the
// requester ID translation that feeds it. False if the board describes neither; wired interrupts
// still work.
//
// A GICv2m frame only needs its registers: it translates nothing, so there is no requester mapping
// and no device table to size.
enum class MessageInterruptKind { kNone, kIts, kV2m };

struct MessageInterruptDescription {
  MessageInterruptKind kind = MessageInterruptKind::kNone;
  MemoryRange registers;
  uint32_t requesterBase = 0;
  uint32_t deviceBase = 0;
  uint32_t requesterCount = 0;
  uint32_t requesterMask = 0xffffffffu;
};

bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description);

// The SMMUv3 units the tree describes (arm,smmu-v3), and the stream each PCI requester presents to
// one of them, from the PCI host's iommu-map. See kernel/iommu.md.
struct SmmuDescription {
  MemoryRange registers;
  uint32_t phandle = 0;

  // dma-coherent: the unit's table walks snoop the processors' caches. Without it the kernel
  // cleans its table writes to memory.
  bool coherent = false;

  // GIC interrupt numbers, by the binding's names, zero for one the node does not name. A unit may
  // name one "combined" interrupt in place of the others.
  unsigned eventInterrupt = 0;
  unsigned priInterrupt = 0;
  unsigned syncInterrupt = 0;
  unsigned errorInterrupt = 0;
  unsigned combinedInterrupt = 0;
};

// Requesters `requesterBase` onward, after iommu-map-mask, present streams `streamBase` onward to
// the unit units[unit].
struct SmmuStreams {
  uint32_t requesterBase = 0;
  uint32_t streamBase = 0;
  uint32_t count = 0;
  size_t unit = 0;
};

struct IommuDescription {
  static constexpr size_t kMaxUnits = 4;
  static constexpr size_t kMaxStreams = 8;

  SmmuDescription units[kMaxUnits];
  size_t unitCount = 0;
  SmmuStreams streams[kMaxStreams];
  size_t streamCount = 0;
  uint32_t requesterMask = 0xffffffffu;
};

// Fills `description`; false if the tree describes no SMMUv3. A unit beyond kMaxUnits, or a map
// entry naming a node that is not one, is left out with a line saying so.
bool devicetreeIommus(const FdtHeader *fdt, IommuDescription &description);

// Adds every device the tree describes to the builder, and returns how many: nodes with a
// compatible property that are not disabled and whose addresses are processor addresses. See the
// definition for what that last condition excludes.
size_t devicetreeDevices(const FdtHeader *fdt, DeviceTableBuilder &builder);

void parseMemoryMap();
void startup(uintptr_t devicetree);
} // namespace desktop::kernel::boot
