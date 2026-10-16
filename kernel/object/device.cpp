/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/device.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>

namespace desktop::kernel {
namespace {

// The I/O space is 16 bits on every architecture that has one.
constexpr uint64_t kPortSpace = 0x10000;

// The address the device uses for a physical page. Without an IOMMU the two are the same; with one,
// this is where the page would be entered in the device's translation.
uint64_t deviceAddress(physaddr_t physical) { return physical; }
} // namespace

Device::Device(uint32_t requester, const DevicePorts *ports, uint32_t count)
    : requester_(requester), portCount_(count) {
  for (uint32_t i = 0; i < count; ++i) {
    ports_[i] = ports[i];
  }
}

Device::~Device() {
  // No lock: nothing else can reach a device whose last reference is gone, so nothing can be
  // allocating or unmapping. Whatever the driver left allocated is released with it, since nothing
  // can use the device's memory without the device.
  while (!memory_.empty()) {
    auto &pageset = memory_.front();
    memory_.pop_front();
    pageset.device_ = nullptr;
    intrusive_ptr_release(&pageset);
  }
}

DeviceRef Device::create(const DeviceDescription &description) {
  if (description.portCount > kMaxDevicePorts) {
    throw InvalidParameterException();
  }

  for (uint32_t i = 0; i < description.portCount; ++i) {
    const auto &run = description.ports[i];
    if (!run.count || (uint64_t{run.base} + run.count > kPortSpace)) {
      throw InvalidParameterException();
    }
  }

  return (new Device(description.requester, description.ports, description.portCount))
      ->makeShared<Device>();
}

bool Device::decodes(uint32_t base, uint32_t count) const {
  for (uint32_t i = 0; i < portCount_; ++i) {
    const auto &run = ports_[i];
    if ((base >= run.base) && (uint64_t{base} + count <= uint64_t{run.base} + run.count)) {
      return true;
    }
  }

  return false;
}

PagesetRef Device::allocate(size_t size, physaddr_t limit, bool contiguous,
                            std::vector<uint64_t> &addresses) {
  PagesetRef created;
  addresses.clear();

  if (contiguous) {
    created = Pageset::createContiguous(size, limit);
    addresses.push_back(deviceAddress(created->address()));
  } else {
    std::vector<physaddr_t> frames;
    created = Pageset::createScatter(size, limit, frames);
    addresses.reserve(frames.size());
    for (auto frame : frames) {
      addresses.push_back(deviceAddress(frame));
    }
  }

  // The list's reference, dropped by unmap() or the destructor.
  intrusive_ptr_add_ref(created.get());

  Spinlock::Region lock(memoryLock_);
  created->device_ = this;
  memory_.push_back(*created);
  return created;
}

bool Device::unmap(Pageset &pageset) {
  {
    Spinlock::Region lock(memoryLock_);
    if (pageset.device_ != this) {
      return false;
    }

    memory_.erase(memory_.iterator_to(pageset));
    pageset.device_ = nullptr;
  }

  // Outside the lock, since it may be the last reference and destroying a pageset frees its pages.
  intrusive_ptr_release(&pageset);
  return true;
}
} // namespace desktop::kernel
