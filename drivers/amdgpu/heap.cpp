/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU frame buffer heap
 *   Desktop Drivers
 **********************************************************/
#include "heap.h"

#include <iterator>

namespace desktop::amdgpu {
namespace {

uint64_t alignUp(uint64_t value, uint64_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

CarveOutHeap::CarveOutHeap(const CarveOutRange &carveOut, uint64_t first, uint64_t size)
    : carveOut_(carveOut), first_(first), size_(size), available_(size) {
  if (size) {
    free_.emplace(first, size);
  }
}

CarveOutRange CarveOutHeap::range(uint64_t offset, size_t size) const {
  return {carveOut_.cpu + offset, carveOut_.gpu + offset, carveOut_.physical + offset, size};
}

std::optional<CarveOutRange> CarveOutHeap::allocate(size_t size, size_t alignment) {
  if (!size || (alignment < kPageSize) || (alignment & (alignment - 1))) {
    return std::nullopt;
  }
  size = alignUp(size, kPageSize);

  for (auto it = free_.begin(); it != free_.end(); ++it) {
    auto [offset, length] = *it;
    auto start = alignUp(offset, alignment);
    if ((start - offset > length) || (length - (start - offset) < size)) {
      continue;
    }

    // Split off what is left on either side of the allocation.
    auto before = start - offset;
    auto after = length - before - size;
    free_.erase(it);
    if (before) {
      free_.emplace(offset, before);
    }
    if (after) {
      free_.emplace(start + size, after);
    }
    available_ -= size;
    return range(start, size);
  }
  return std::nullopt;
}

void CarveOutHeap::free(const CarveOutRange &range) {
  auto offset = range.physical - carveOut_.physical;
  auto size = alignUp(range.size, kPageSize);
  available_ += size;

  // Merge with the free ranges on either side.
  auto next = free_.lower_bound(offset);
  if ((next != free_.end()) && (offset + size == next->first)) {
    size += next->second;
    next = free_.erase(next);
  }
  if (next != free_.begin()) {
    auto previous = std::prev(next);
    if (previous->first + previous->second == offset) {
      previous->second += size;
      return;
    }
  }
  free_.emplace(offset, size);
}

volatile uint8_t *CarveOutHeap::at(uint64_t physical) const {
  auto start = carveOut_.physical + first_;
  if ((physical < start) || (physical - start >= size_)) {
    return nullptr;
  }
  return carveOut_.cpu + (physical - carveOut_.physical);
}
} // namespace desktop::amdgpu
