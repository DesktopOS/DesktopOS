/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devices
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/error.h>
#include <base/object.h>
#include <base/pageset.h>
#include <base/system/device.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Orders what this processor reads and writes before it with what it does after, as a device that
// shares its memory sees them: a command is written before the register that hands it over, and an
// answer is read after what says it is there. A fence between threads may reach only the
// processors.
inline void deviceFence() {
#if defined(__aarch64__)
  asm volatile("dmb osh" ::: "memory");
#else
  std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

class DeviceRef;

// An owned device. A driver receives one with DriverProvider.bind; closing the last handle releases
// every allocation the device still holds.
using Device = Owned<DeviceRef>;

// The kernel's record of one device: what a driver asks the kernel for on the device's behalf goes
// through it. See <base/system/device.h>.
class DeviceRef : public ObjectRef<DeviceTag, DeviceRef> {
public:
  using ObjectRef::ObjectRef;

  // Describes a device to the kernel. `system` needs kCreateDevice, which only the Device Manager
  // has.
  static Device create(SystemHandle system, const DeviceDescription &description) {
    DeviceHandle device;
    check(deviceCreate(system, &description, &device));
    return Device(device);
  }

  // Memory the device can reach, one device address per page in `addresses`, ascending. Memory lies
  // below `addressLimit`, or anywhere for zero. `options` is as for PagesetRef::create.
  Pageset allocate(size_t size, uint64_t addressLimit, uint64_t *addresses,
                   uint32_t options = 0) const {
    PagesetHandle pageset;
    check(deviceAllocate(handle_, size, addressLimit, options, &pageset, addresses));
    return Pageset(pageset);
  }

  // The same, as one run of device addresses starting at `address`.
  Pageset allocateContiguous(size_t size, uint64_t addressLimit, uint64_t &address,
                             uint32_t options = 0) const {
    PagesetHandle pageset;
    check(deviceAllocate(handle_, size, addressLimit, options | kDeviceContiguous, &pageset,
                         &address));
    return Pageset(pageset);
  }

  // Has the device reach memory another device was allocated, one device address per page in
  // `addresses`. See deviceMap.
  void map(PagesetHandle pageset, uint64_t addressLimit, uint64_t *addresses) const {
    check(deviceMap(handle_, pageset, addressLimit, addresses));
  }

  // Ends the device's use of memory allocate or map gave it, once the device has stopped using it.
  // The pages are freed when nothing else holds the pageset.
  void unmap(PagesetHandle pageset) const { check(deviceUnmap(handle_, pageset)); }

  // Opens `count` of the device's ports from `base` for this process, permanently. x86-64 only; see
  // <base/ioport.h> for the instructions.
  void grantPorts(uint32_t base, uint32_t count) const {
    check(deviceGrantPorts(handle_, base, count));
  }
};
} // namespace desktop::base
