/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/device.h>
#include <base/system/handle.h>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <kernel/object.h>
#include <kernel/pageset.h>
#include <kernel/spinlock.h>
#include <vector>

namespace desktop::kernel {

class Device;
using DeviceRef = boost::intrusive_ptr<Device>;

// One device, as the Device Manager describes it to the kernel: its PCI requester, the ports it
// decodes, and the memory allocated for it to reach. A driver's handle to it is what bounds the
// requests the driver makes for the device; see deviceCreate.
//
// The memory is the device's address space. Without an IOMMU a device address is the physical
// address, and all this object does is keep the pages where they are for as long as the device may
// reach them. With one, allocate() and unmap() would add and remove entries in the translation for
// this device's requester, which every Device made for that requester shares; see
// kernel/iommu-proposal.md.
class Device : public Object {
public:
  using Rights = DeviceRights;

  ~Device();

  ObjectType type() const override { return ObjectType::kDevice; }

  // Throws InvalidParameterException for more than kMaxDevicePorts runs, or one that is empty or
  // past the I/O space.
  static DeviceRef create(const DeviceDescription &description);

  uint32_t requester() const { return requester_; }

  // Whether `count` ports from `base` lie within one of the device's runs.
  bool decodes(uint32_t base, uint32_t count) const;

  // Allocates zeroed memory below `limit` and holds it for the device until unmap() or this is
  // destroyed. `addresses` receives the device address of each page, ascending, or with
  // `contiguous` the one address of a single run.
  //
  // Throws OutOfMemoryException if the memory cannot be found, and OutOfBoundsException for a
  // contiguous size beyond the allocator's largest block.
  PagesetRef allocate(size_t size, physaddr_t limit, bool contiguous,
                      std::vector<uint64_t> &addresses);

  // Stops holding memory allocate() gave this device. False if it did not, or already stopped.
  bool unmap(Pageset &pageset);

private:
  Device(uint32_t requester, const DevicePorts *ports, uint32_t count);

  const uint32_t requester_;
  uint32_t portCount_ = 0;
  DevicePorts ports_[kMaxDevicePorts] = {};

  // The memory allocated for the device, each entry holding a reference to its pageset. Intrusive
  // so linking and unlinking allocate nothing under the lock.
  boost::intrusive::list<Pageset, boost::intrusive::base_hook<DeviceMemoryHook>> memory_;
  Spinlock memoryLock_{"device memory"};
};
} // namespace desktop::kernel
