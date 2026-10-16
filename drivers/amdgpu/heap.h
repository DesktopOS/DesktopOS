/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU frame buffer heap
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

namespace desktop::amdgpu {

// The part of the carve-out the driver hands out: page tables and buffers. First fit over a list
// of free ranges, merged as they are freed. Memory comes back as it was left, not cleared.
class CarveOutHeap {
public:
  static constexpr size_t kPageSize = 4096;

  // Manages `size` bytes of `carveOut` from byte `first`. Both are page multiples.
  CarveOutHeap(const CarveOutRange &carveOut, uint64_t first, uint64_t size);

  // `size` bytes, rounded up to pages, whose start is a multiple of `alignment` (a power of two of
  // at least a page). Empty if no free range has room.
  std::optional<CarveOutRange> allocate(size_t size, size_t alignment = kPageSize);

  // Returns a range allocate gave out.
  void free(const CarveOutRange &range);

  // The CPU's address of a page of the heap given its physical address, as a page directory entry
  // holds it. Null outside the heap.
  volatile uint8_t *at(uint64_t physical) const;

  // Bytes free, and bytes managed.
  uint64_t available() const { return available_; }
  uint64_t size() const { return size_; }

private:
  CarveOutRange range(uint64_t offset, size_t size) const;

  CarveOutRange carveOut_;
  uint64_t first_;
  uint64_t size_;
  uint64_t available_;
  // Free ranges by offset from the carve-out's start.
  std::map<uint64_t, uint64_t> free_;
};
} // namespace desktop::amdgpu
