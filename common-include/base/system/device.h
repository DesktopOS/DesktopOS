/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

// In desktop rather than desktop::base, as the handle types are: the generated kernel handlers in
// desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// A device's PCI requester when it has none: it is not a PCI function.
inline constexpr uint32_t kNoRequester = 0xffffffffu;

// One run of I/O ports a device decodes.
struct DevicePorts {
  uint32_t base;
  uint32_t count;
};

// The most port runs one device can have. The PC's legacy devices have one or two.
inline constexpr uint32_t kMaxDevicePorts = 8;

// What deviceCreate is told about a device: the facts that decide what its handle may reach.
struct DeviceDescription {
  // Identifies a PCI function to the interrupt controller and, on a machine with one, the IOMMU:
  // (segment << 16) | (bus << 8) | (device << 3) | function. kNoRequester for anything else.
  uint32_t requester;

  // How many entries of `ports` are used.
  uint32_t portCount;
  DevicePorts ports[kMaxDevicePorts];

  // The physical address of the device's first registers, or zero for none. It names a device that
  // is no PCI function to the IOMMU, where the kernel drives one in front of it.
  uint64_t registers;
};

// A deviceAllocate option: the memory is one run of device addresses, reported as one address
// rather than one per page. Separate from the pageset options deviceAllocate also takes, which use
// the low bits.
inline constexpr uint32_t kDeviceContiguous = 1u << 8;

// DeviceInfo flags: an IOMMU translates the device, so it reaches only memory allocated for its
// requester's devices, or for those with its registers.
inline constexpr uint32_t kDeviceTranslated = 1u << 0;

// What objectInfo reports about a device beyond what every object has.
struct DeviceInfo {
  // As deviceCreate was told it.
  uint32_t requester;

  // kDeviceTranslated.
  uint32_t flags;

  // Accesses the IOMMU refused the device since the machine started, whichever of its drivers
  // caused them. Zero for a device no IOMMU translates.
  uint64_t faults;
};
} // namespace desktop

namespace desktop::base {

// Creates a device: the authority a driver uses for everything it needs from the kernel for one
// device, besides its register windows and wired interrupt, which the Device Manager creates for
// it. Requires kCreateDevice, which only the Device Manager holds; a driver receives its device's
// handle with DriverProvider.bind. See drivers/README.md#devices.
//
// The handle confines what a driver can name to the facts here: message interrupts carry this
// device's requester, and port grants are limited to its ports. Memory the device reads and writes
// comes from deviceAllocate, which reports device addresses rather than physical ones. Where an
// IOMMU the kernel drives is in front of the requester, the requester has a translation of its
// own, made the first time a device names it and shared by every device made for it, and the
// device reaches only memory allocated through those devices. So has a device that is no PCI
// function, by its registers, where firmware says an IOMMU is in front of it. See kernel/iommu.md.
//
// kInvalid for more than kMaxDevicePorts runs, or a run that is empty or extends past the 16-bit
// I/O space. Ports are accepted on every architecture; only granting them needs an I/O space.
// kAccessDenied for a requester the kernel keeps for itself: on the PC, those firmware says an I/O
// APIC presents, and on AMD-Vi an HPET's and the unit's own function's as well.
// kNoMemory if the requester's translation cannot be made.
SystemCall SystemCallError deviceCreate(SystemHandle system, const DeviceDescription *description,
                                        DeviceHandle *device);

// Allocates memory the device can read and write, and reports its device addresses.
//
// Every page is zeroed and present before the call returns, and stays at the same device address
// until deviceUnmap or the device's last handle closes; until then the pages are kept even if
// every handle to and mapping of the pageset is gone, since the device may still be using them.
// Unlike other memory, they are never compressed, moved, discarded or made volatile, and the
// pageset cannot be resized.
//
// `addresses` receives one device address per page, in pageset-offset order, ascending so that
// neighboring pages can be combined into scatter/gather runs. The pages come in the largest
// allocator blocks free, up to 2 MB, each aligned to its size, so how long the runs are depends on
// how fragmented memory is. With kDeviceContiguous it receives
// one address, that of the first byte, and the whole pageset is one run from there, aligned as an
// allocator block of its size, up to 4 MB. Every address is below `addressLimit`, the end of what
// the device can reach, or anywhere for zero. `flags` is kDeviceContiguous and the options of
// pagesetCreate.
//
// For a translated device (kDeviceTranslated) the addresses are the translation's own, by default
// taken from the ranges the memory map gives as RAM, and the pages behind them come from anywhere;
// a run is contiguous only in device addresses. Without kDeviceContiguous they are one run too,
// from a multiple of 2 MB for memory at least that long, and of 64 KB for memory at least that, so
// a device with pages of those sizes can map it with them. Where the IOMMU's pages are larger than
// the processor's, the pageset is `size` rounded up to whole ones, and `addresses` still receives
// one for each page of `size`. Otherwise the addresses are the pages' physical ones.
//
// Requires kAllocate on the device. The pages are charged to the calling process, as
// pagesetCreate's are. kOutOfBounds for a contiguous size larger than the allocator's largest
// block, for an untranslated device; kNoMemory if the memory or the addresses cannot be found
// within the limit.
SystemCall SystemCallError deviceAllocate(DeviceHandle device, size_t size, uint64_t addressLimit,
                                          uint32_t flags, PagesetHandle *pageset,
                                          uint64_t *addresses);

// Ends the device's use of memory deviceAllocate gave it. The pages are freed once nothing else
// holds the pageset.
//
// The device must no longer be using it: a driver stops whatever DMA the memory took part in first.
// For a translated device the memory is removed from the translation, and the IOMMU confirms it no
// longer uses it, before this returns, so a device that is still writing faults rather than writing
// pages the allocator has handed to someone else. Requires kAllocate on the device. kNotFound if
// the pageset was not allocated for this device or was already unmapped.
SystemCall SystemCallError deviceUnmap(DeviceHandle device, PagesetHandle pageset);

// Allows the calling process to use `in` and `out` on `count` ports from `base`, for the life of
// the process; grants cannot be returned. Requires kIoPorts on the device, and the range must lie
// within one of the device's port runs (kAccessDenied otherwise).
//
// A bad handle returns kBadFile and an empty range or one past the 16-bit I/O space kInvalid,
// whatever the architecture. On one without an I/O space (every one here but x86-64), a valid
// request returns kNoCall. kOutOfBounds means the process already holds the maximum number of
// ranges.
//
// Ports are not exclusive: two processes granted the same range can both use it.
SystemCall SystemCallError deviceGrantPorts(DeviceHandle device, uint32_t base, uint32_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/device.calls.h>
