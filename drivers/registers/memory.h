/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory a device reaches
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/device.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>

namespace desktop::drivers {
// Memory a device of an Apple processor reaches, mapped here while this lasts.
struct Memory {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *bytes = nullptr;
  uint64_t address = 0;
  size_t size = 0;
};

// At least `size` bytes of it, in whole pages of 16 KB. The device sees what the processors' caches
// hold. Throws if there is none.
Memory allocate(const base::Device &device, size_t size);
} // namespace desktop::drivers
