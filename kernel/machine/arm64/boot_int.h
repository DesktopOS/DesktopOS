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
#include <arch/performance.h>
#include <cstring>
#include <desktop/boot_source.h>
#include <desktop/devicetree.h>
#include <desktop/ram_disk.h>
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
// The devicetree the firmware left at `physical`, mapped through the boot page tables, or null if
// what is there is not one. Logs nothing, since placeKernel calls it before there is anywhere to
// write.
const FdtHeader *mapDevicetree(physaddr_t physical);

// The /memory nodes, and the ranges the firmware reserved: the header's own list, and the nodes
// under /reserved-memory that say where they are. Both fill the caller's array and return how many
// were found, which exceeds `capacity` if they did not fit: a memory map that does not fit should
// be reported, not silently truncated.
size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);

// The nodes under /reserved-memory that the first enabled node compatible with `compatible` names
// (`memory-region`): memory the boot loader set aside for that device and its driver.
size_t devicetreeMemoryRegions(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                               size_t capacity);

// The ramdisk's range, from /chosen. False if the machine was started without one. It is the boot
// archive, alone or followed on the next page by a RamDiskList.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range);

// Where the EFI loader was read from, which it puts under /chosen. False if another loader started
// the machine.
bool devicetreeBootSource(const FdtHeader *fdt, SystemBootSource &source);

// The command line from /chosen. The result points into the blob and is not necessarily terminated;
// the caller must copy it before the tree becomes unreachable. False if there is no command line.
bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length);

// The bytes of /chosen/rng-seed, pointing into the blob. False if the firmware provided none.
bool devicetreeRandomSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length);

// The bytes of /chosen/kaslr-seed, which the firmware provides for choosing the kernel's layout
// (kernel/layout.md), pointing into the blob. False if there is none or it is empty.
bool devicetreeLayoutSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length);

// The serial port /chosen's stdout-path names, which boot reports through. False if it names none,
// or one the kernel has no driver for.
enum class ConsoleKind { kNone, kPl011, kS5l };

struct ConsoleDescription {
  ConsoleKind kind = ConsoleKind::kNone;
  physaddr_t registers = 0;
};

bool devicetreeConsole(const FdtHeader *fdt, ConsoleDescription &console);

// The screen the boot loader left lit, as a simple-framebuffer node under /chosen describes it:
// where its pixels are and how they are laid out. False if there is none, or the kernel cannot draw
// on it.
bool devicetreeFramebuffer(const FdtHeader *fdt, MemoryRange &memory, FramebufferLayout &layout);

// Has the kernel's output go to a port, which mapEarlyDevices has mapped. Until it is called, and
// with one of kind kNone, there is none and the output goes nowhere.
void selectConsole(const ConsoleDescription &console);

// Maps a Mac's watchdog, and stops it if the firmware left it running. It is what resets a Mac.
void initializeWatchdog(const MemoryRange &registers);

// Every processor in /cpus, in tree order, which puts the boot processor first. Returns the count,
// which exceeds `capacity` if they did not fit.
size_t devicetreeProcessors(const FdtHeader *fdt, ProcessorDescription *processors,
                            size_t capacity);

// What each cluster of processors can run at, of those whose registers the kernel knows. Returns
// how many there are.
size_t devicetreeSpeeds(const FdtHeader *fdt, SpeedDescription *clusters, size_t capacity);

// How to start processors through PSCI: whether its conduit is hvc or smc, and the CPU_ON function
// ID, left alone if the tree gives none. False if the tree describes no PSCI.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn);

// The register windows of the first enabled node whose compatible list contains `compatible`, in
// reg order. Returns how many there are, which is zero if there is no such node.
size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity);

// The interrupt of the generic timer EL1 has, the physical one or the virtual one, as the kernel
// numbers it. False if the tree does not say.
bool devicetreeTimer(const FdtHeader *fdt, bool physical, unsigned &interrupt);

// The memory windows of the PCI hosts, where their devices' registers are given places.
size_t devicetreePciWindows(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity);

// Whichever message interrupt controller the PCI host's msi-map refers to, and for an ITS, the
// requester ID translation that feeds it. False if the board describes none; wired interrupts still
// work.
//
// A GICv2m frame only needs its registers: it translates nothing, so there is no requester mapping
// and no device table to size. A Mac's ports take their devices' messages themselves, and only the
// interrupts they raise are described.
enum class MessageInterruptKind { kNone, kIts, kV2m, kPorts };

struct MessageInterruptDescription {
  MessageInterruptKind kind = MessageInterruptKind::kNone;
  MemoryRange registers;
  uint32_t requesterBase = 0;
  uint32_t deviceBase = 0;
  uint32_t requesterCount = 0;
  uint32_t requesterMask = 0xffffffffu;
  unsigned firstInterrupt = 0;
  unsigned interruptCount = 0;
};

bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description);

// The IOMMUs in front of the PCI host, and the stream each PCI requester presents to one of them,
// from the host's iommu-map; and those in front of a Mac's USB controllers, from each one's own
// `iommus`. See kernel/iommu.md.
enum class IommuKind { kSmmuV3, kDart };

struct IommuUnitDescription {
  IommuKind kind = IommuKind::kSmmuV3;
  MemoryRange registers;
  uint32_t phandle = 0;

  // dma-coherent: the unit's table walks snoop the processors' caches. Without it the kernel
  // cleans its table writes to memory. A DART's always do.
  bool coherent = false;

  // Interrupt numbers, by the SMMUv3 binding's names, zero for one the node does not name. A unit
  // may name one "combined" interrupt in place of the others. A DART has one, for its errors.
  unsigned eventInterrupt = 0;
  unsigned priInterrupt = 0;
  unsigned syncInterrupt = 0;
  unsigned errorInterrupt = 0;
  unsigned combinedInterrupt = 0;
};

// Requesters `requesterBase` onward, after iommu-map-mask, present streams `streamBase` onward to
// the unit units[unit].
struct IommuStreams {
  uint32_t requesterBase = 0;
  uint32_t streamBase = 0;
  uint32_t count = 0;
  size_t unit = 0;
};

// A device that is no PCI function, by its first registers, and the streams it presents, which may
// share a unit.
struct IommuDevice {
  static constexpr size_t kMaxStreams = 3;
  static constexpr size_t kMaxWindows = 6;
  struct Stream {
    size_t unit = 0;
    uint32_t stream = 0;
  };

  uint64_t registers = 0;
  Stream streams[kMaxStreams];
  size_t streamCount = 0;

  // Whether the boot loader left the device running, so that its units have power and translate for
  // it already, through tables that have to be kept.
  bool running = false;

  // The end of the addresses it can use.
  uint64_t addressEnd = uint64_t{1} << 32;

  // The registers it reaches itself, which its units have to map for it.
  MemoryRange windows[kMaxWindows];
  size_t windowCount = 0;
};

struct IommuDescription {
  static constexpr size_t kMaxUnits = 16;
  static constexpr size_t kMaxStreams = 8;
  static constexpr size_t kMaxDevices = 8;
  static constexpr size_t kMaxWindows = 4;

  IommuUnitDescription units[kMaxUnits];
  size_t unitCount = 0;
  IommuStreams streams[kMaxStreams];
  size_t streamCount = 0;
  uint32_t requesterMask = 0xffffffffu;
  IommuDevice devices[kMaxDevices];
  size_t deviceCount = 0;

  // The bus addresses the PCI host's windows take, where a function's access may reach another
  // function rather than a unit.
  MemoryRange windows[kMaxWindows];
  size_t windowCount = 0;
};

// Fills `description`; false if nothing is behind a unit the kernel has a driver for. A unit beyond
// kMaxUnits, or a reference to a node that is not one, is left out with a line saying so.
bool devicetreeIommus(const FdtHeader *fdt, IommuDescription &description);

// Adds to the builder the devices the kernel describes itself, the tree at `tree` among them. See
// the definition.
void devicetreeDevices(const FdtHeader *fdt, const MemoryRange &tree, DeviceTableBuilder &builder);

// Wipes the seeds from the tree, once nothing more is to be read of them.
void eraseDevicetreeSeeds(const FdtHeader *fdt);

void startup(uintptr_t devicetree);
} // namespace desktop::kernel::boot
