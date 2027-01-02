/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory a device reaches
 *   Desktop Drivers
 **********************************************************/
#include "memory.h"

namespace desktop::drivers {
namespace {
// What the processor and its devices map memory in.
constexpr size_t kPage = 0x4000;
} // namespace

Memory allocate(const base::Device &device, size_t size) {
  Memory memory;
  memory.size = (size + kPage - 1) & ~(kPage - 1);
  memory.pages = device.allocateContiguous(memory.size, 0, memory.address);
  memory.mapping = base::Vmar::reserve(kCurrentAddressSpace, memory.size);
  memory.bytes = reinterpret_cast<uint8_t *>(
      memory.mapping.map(memory.pages, memory.size, MemoryPermissions::kReadWrite,
                         MemoryCache::kWriteBack, 0, memory.mapping.start()));
  return memory;
}
} // namespace desktop::drivers
