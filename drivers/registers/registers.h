/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Register windows
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <device.rpc.h>

namespace desktop::drivers {
// A window of a device's registers, mapped for as long as this lasts.
class Registers {
public:
  Registers() = default;
  Registers(base::Pageset pages, uint64_t offset, uint64_t size,
            MemoryCache cache = MemoryCache::kStrongUncacheable);

  volatile uint8_t *base() const { return base_; }
  size_t size() const { return size_; }

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *base_ = nullptr;
  size_t size_ = 0;
};

// Window `index` of the device's, from the Device Manager. Empty if it has no such window.
base::Async<Registers> window(rpc::DeviceManager::Client &manager, uint32_t index);

// The same for a window that is memory, which the boot loader set aside for the device.
base::Async<Registers> memory(rpc::DeviceManager::Client &manager, uint32_t index);
} // namespace desktop::drivers
