/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory a radio can reach
 *   Desktop Drivers
 **********************************************************/
#include "dma.h"
#include "bsd/host.h"

#include <array>
#include <base/device.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <bit>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <vector>

namespace desktop::wireless {
namespace {
constexpr size_t kPageSize = 0x1000;

// Small allocations round up to a power of two between these, so an item of each size is aligned
// to its size on the bus, and chunks are carved into them.
constexpr size_t kSmallest = 64;
constexpr size_t kLargest = 64 * 1024;
constexpr size_t kClasses = std::countr_zero(kLargest) - std::countr_zero(kSmallest) + 1;
constexpr size_t kChunkSize = 512 * 1024;

struct Region {
  size_t size;
  uint64_t bus;
  bool dedicated; // one allocation's own block, rather than a chunk of small ones
  base::Pageset pages;
  base::Vmar mapping;
};

class Arena {
public:
  explicit Arena(uint64_t limit) : limit_(limit) {}

  void use(base::DeviceRef device) {
    std::lock_guard guard(lock_);
    if (!device_.valid()) {
      device_ = device;
    }
  }

  void *allocate(size_t size, size_t alignment, uint64_t *address) {
    std::lock_guard guard(lock_);
    void *memory;
    if (size <= kLargest && alignment <= classSize(size)) {
      memory = small(size);
    } else {
      memory = dedicated(size);
    }
    if (memory == nullptr) {
      return nullptr;
    }
    std::memset(memory, 0, size);
    lookup(memory, address);
    return memory;
  }

  void free(void *memory, size_t size) {
    std::lock_guard guard(lock_);
    auto found = find(memory);
    if (found == regions_.end()) {
      bsd_host_panic("freeing DMA memory the arena never allocated");
    }
    if (found->second.dedicated) {
      // The layer frees memory only once the device is done with it.
      try {
        device_.unmap(found->second.pages);
      } catch (const std::exception &thrown) {
        base::logError("Could not release DMA memory: %s.", thrown.what());
      }
      regions_.erase(found);
      return;
    }
    free_[classOf(size)].push_back(memory);
  }

  size_t address(const void *memory, uint64_t *address) {
    std::lock_guard guard(lock_);
    return lookup(memory, address);
  }

private:
  static size_t classSize(size_t size) {
    return std::bit_ceil(size < kSmallest ? kSmallest : size);
  }
  static size_t classOf(size_t size) {
    return std::countr_zero(classSize(size)) - std::countr_zero(kSmallest);
  }

  void *small(size_t size) {
    auto which = classOf(size);
    auto &list = free_[which];
    if (!list.empty()) {
      auto *memory = list.back();
      list.pop_back();
      return memory;
    }

    // Carved from the current chunk at the next offset its size divides on the bus.
    auto bytes = classSize(size);
    if (chunk_ != regions_.end()) {
      auto &region = chunk_->second;
      auto offset = ((region.bus + used_ + bytes - 1) & ~(uint64_t{bytes} - 1)) - region.bus;
      if (offset + bytes <= region.size) {
        used_ = offset + bytes;
        return reinterpret_cast<void *>(chunk_->first + offset);
      }
    }

    auto created = create(kChunkSize, false);
    if (created == regions_.end()) {
      return nullptr;
    }
    chunk_ = created;
    auto &region = chunk_->second;
    auto offset = ((region.bus + bytes - 1) & ~(uint64_t{bytes} - 1)) - region.bus;
    used_ = offset + bytes;
    return reinterpret_cast<void *>(chunk_->first + offset);
  }

  void *dedicated(size_t size) {
    auto created = create((size + kPageSize - 1) & ~(kPageSize - 1), true);
    return created == regions_.end() ? nullptr : reinterpret_cast<void *>(created->first);
  }

  std::map<uintptr_t, Region>::iterator create(size_t size, bool dedicated) {
    if (!device_.valid()) {
      base::logError("DMA memory was asked for before the device was bound.");
      return regions_.end();
    }

    try {
      uint64_t bus = 0;
      auto pages = device_.allocateContiguous(size, limit_, bus);
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
      auto start = reinterpret_cast<uintptr_t>(mapping.map(
          pages, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping.start()));
      return regions_
          .emplace(start, Region{size, bus, dedicated, std::move(pages), std::move(mapping)})
          .first;
    } catch (const std::exception &thrown) {
      base::logError("Could not allocate %zu bytes of DMA memory: %s.", size, thrown.what());
      return regions_.end();
    }
  }

  std::map<uintptr_t, Region>::iterator find(const void *memory) {
    auto at = reinterpret_cast<uintptr_t>(memory);
    auto found = regions_.upper_bound(at);
    if (found == regions_.begin()) {
      return regions_.end();
    }
    --found;
    return at < found->first + found->second.size ? found : regions_.end();
  }

  size_t lookup(const void *memory, uint64_t *address) {
    auto found = find(memory);
    if (found == regions_.end()) {
      return 0;
    }
    auto offset = reinterpret_cast<uintptr_t>(memory) - found->first;
    *address = found->second.bus + offset;
    return found->second.size - offset;
  }

  uint64_t limit_;
  base::DeviceRef device_;
  std::mutex lock_;
  std::map<uintptr_t, Region> regions_;
  std::map<uintptr_t, Region>::iterator chunk_ = regions_.end();
  size_t used_ = 0;
  std::array<std::vector<void *>, kClasses> free_;
};

// Reached by the layer's threads until the process ends, so never destroyed.
Arena *arena = nullptr;

void *allocate(size_t size, size_t alignment, uint64_t *address) {
  return arena->allocate(size, alignment, address);
}
void release(void *memory, size_t size) { arena->free(memory, size); }
size_t address(const void *memory, uint64_t *address) { return arena->address(memory, address); }

constexpr bsd_host_dma kDeviceMemory = {allocate, release, address};
} // namespace

void useDeviceMemory(uint64_t addressLimit) {
  if (arena == nullptr) {
    arena = new Arena(addressLimit);
  }
  bsd_host_set_dma(&kDeviceMemory);
}

void useDevice(base::DeviceRef device) { arena->use(device); }

} // namespace desktop::wireless
