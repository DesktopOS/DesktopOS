/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// The virt board's memory map, so far as it is fixed. RAM always starts here, and the kernel is
// linked a couple of megabytes above it; everything else this machine has -- how much RAM, where
// the interrupt controller and the timer are -- comes out of the devicetree.
constexpr physaddr_t kRamBase = 0x40000000;

// The flattened devicetree header, which is all of the format this needs so far. Every field is
// big-endian regardless of the machine, so nothing here may be read without swapping.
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

// Physical memory as start.S's block descriptors present it, which is the only way to reach it
// before the memory manager exists. Valid for the first gigabyte of RAM, which is where anything
// the firmware left behind is.
inline const void *physicalToBootVirtual(physaddr_t address) {
  return reinterpret_cast<const void *>(address + 0xffffffff80000000UL);
}

const FdtHeader *findDevicetree(uintptr_t fromRegister);

// The /memory nodes, and the ranges the firmware has asked not be touched. Both write into the
// caller's array and return how many they found, which is more than `capacity` if there were more
// than would fit -- a memory map that does not fit is something to report, not to silently
// truncate.
size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);

// Where the boot archive is, from /chosen. False when this machine was started without one.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range);

// What the firmware was told to pass, from /chosen. What comes back points into the blob and is not
// necessarily terminated; the caller copies it before the tree stops being reachable. False when
// this machine was started without a command line.
bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length);

// The bytes of /chosen/rng-seed, pointing into the blob. False when the firmware left none.
bool devicetreeRandomSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length);

// The affinity of every processor, from /cpus, in the order the tree lists them -- which puts the
// one this kernel booted on first. Returns how many there are, more than `capacity` if there were
// more than would fit.
size_t devicetreeProcessors(const FdtHeader *fdt, uint64_t *affinities, size_t capacity);

// How a processor is turned on: whether the PSCI conduit is hvc or smc, and the function identifier
// to ask CPU_ON by. False when the tree describes no PSCI at all, which is a board whose secondary
// cores are started some other way.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn);

// The register windows of the node whose compatible list contains `compatible`, in the order the
// node's reg property gives them. Returns how many it found, or zero if there is no such node.
size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity);

// The interrupt identifiers of the node whose compatible list contains `compatible`, decoded from
// its interrupts property into the numbers the GIC uses.
size_t devicetreeInterrupts(const FdtHeader *fdt, const char *compatible, unsigned *interrupts,
                            size_t capacity);

// Whichever message interrupt controller the PCI host's msi-map points at, and, for an ITS, the
// requester-ID translation that feeds it. False means this board describes neither; wired
// interrupts remain available.
//
// A GICv2m frame needs nothing but its registers: it translates nothing, so there is no requester
// to map and no device table to size.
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

// Every device the tree describes, added to the builder. Returns how many, which is how many nodes
// carried a compatible property, were not disabled, and sit where their addresses are the
// processor's. See the definition for what that last one leaves out.
size_t devicetreeDevices(const FdtHeader *fdt, DeviceTableBuilder &builder);

void parseMemoryMap();
void startup(uintptr_t devicetree);
} // namespace desktop::kernel::boot
