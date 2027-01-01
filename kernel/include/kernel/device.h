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
namespace iommu {
class Translation;
}

class Device;
using DeviceRef = boost::intrusive_ptr<Device>;

// The device whose MMU takes the processors' broadcast invalidations, by its first registers: the
// GPU of an Apple silicon Mac. Zero where there is none. Set as the machine starts.
extern physaddr_t SharedTlbDevice;

// The address spaces it numbers, and its page size.
constexpr uint32_t kSharedTlbSpaces = 256;
constexpr size_t kSharedTlbPage = 0x4000;

// Drops what that device has cached of a space's translations. See deviceInvalidate. Only called
// where SharedTlbDevice is set.
void invalidateSharedTlb(uint32_t space, uint64_t address, uint64_t size);

// One device, as the Device Manager describes it to the kernel: its PCI requester, the ports it
// decodes, and the memory allocated for it to reach. A driver's handle to it is what bounds the
// requests the driver makes for the device; see deviceCreate.
//
// The memory is the device's address space. When an IOMMU translates the requester, allocate() and
// unmap() add and remove entries in the requester's translation, which every Device made for that
// requester shares, so the device reaches that memory and nothing else (see
// kernel/iommu.md). Otherwise a device address is the physical address, and all this
// object does is keep the pages where they are for as long as the device may reach them.
class Device : public Object {
public:
  using Rights = DeviceRights;

  ~Device();

  ObjectType type() const override { return ObjectType::kDevice; }
  void fillInfo(ObjectInfo &info) override;

  // Throws InvalidParameterException for more than kMaxDevicePorts runs, or one that is empty or
  // past the I/O space, AccessDeniedException for a requester the kernel keeps for itself (see
  // iommu::Unit::keeps), and OutOfMemoryException if the requester's translation cannot be made.
  static DeviceRef create(const DeviceDescription &description);

  uint32_t requester() const { return requester_; }
  bool translated() const { return translation_; }

  // The requester's translation, which outlives every Device, or null.
  iommu::Translation *translation() const { return translation_; }

  // Whether the processors' invalidations are how its driver drops what its MMU has cached.
  bool sharesTlb() const { return sharesTlb_; }

  // Whether `count` ports from `base` lie within one of the device's runs.
  bool decodes(uint32_t base, uint32_t count) const;

  // Allocates zeroed memory whose device addresses are below `limit` and holds it for the device
  // until unmap() or this is destroyed. `addresses` receives the device address of each page,
  // ascending, or with `contiguous` the one address of a single run.
  //
  // For a translated device the pages come from anywhere and the addresses from its translation, a
  // contiguous run aligned as an allocator block of its size would be, up to the largest block's
  // alignment. Otherwise the addresses are the pages' own.
  //
  // Throws OutOfMemoryException if the memory or the addresses cannot be found, and, for an
  // untranslated device, OutOfBoundsException for a contiguous size beyond the allocator's largest
  // block.
  PagesetRef allocate(size_t size, physaddr_t limit, bool contiguous,
                      std::vector<uint64_t> &addresses);

  // Has the device reach the memory of a pinned pageset another device was allocated, and holds it
  // until unmap() or this is destroyed. `addresses` receives the device address of each page. The
  // limit is for an untranslated device, whose addresses are the pages' own.
  //
  // Throws InvalidParameterException for a pageset that is not one, or whose pages do not come in
  // whole ones of the translation's, AlreadyExistsException if the device holds it already,
  // OutOfBoundsException for a page past the limit, and OutOfMemoryException if the addresses or
  // the tables cannot be had.
  void map(Pageset &pageset, physaddr_t limit, std::vector<uint64_t> &addresses);

  // Stops holding memory allocate() or map() gave this device. False if neither did, or already
  // stopped. A translated device's entries are removed, and the unit confirms it stopped using
  // them, before the pages can be freed.
  bool unmap(Pageset &pageset);

private:
  Device(const DeviceDescription &description, iommu::Translation *translation);

  // Memory another device was allocated, and where it starts in this one's translation.
  struct Borrowed : boost::intrusive::list_base_hook<> {
    PagesetRef pageset;
    uint64_t address = 0;
  };
  void release(const Borrowed &borrowed);

  // Removes the pageset's entries from the translation, if the device has one, then drops this
  // device's reference to it.
  void release(Pageset &pageset);

  const uint32_t requester_;
  const bool sharesTlb_;

  // The requester's translation, which outlives every Device, or null for a device no IOMMU
  // translates.
  iommu::Translation *const translation_;
  uint32_t portCount_ = 0;
  DevicePorts ports_[kMaxDevicePorts] = {};

  // The memory allocated for the device, each entry holding a reference to its pageset. Intrusive
  // so linking and unlinking allocate nothing under the lock.
  boost::intrusive::list<Pageset, boost::intrusive::base_hook<DeviceMemoryHook>> memory_;
  Spinlock memoryLock_{"device memory"};

  // What map() gave it, under the same lock. Each is made before and destroyed after it is held.
  boost::intrusive::list<Borrowed> borrowed_;
};
} // namespace desktop::kernel
