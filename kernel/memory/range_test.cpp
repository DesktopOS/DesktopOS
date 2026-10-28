/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address range allocator self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/range_allocator.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

constexpr uintptr_t kPage = 0x1000;

using Ranges = RangeAllocator<size_t>;

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}

// What findFree should answer, found by walking every hole in order rather than through the tree's
// summaries: the first hole starts at the range's start, and every later one a gap after a span.
uintptr_t walkedFree(const Ranges &ranges, size_t size, size_t gap, size_t alignment,
                     uintptr_t floor, uintptr_t ceiling) {
  floor = std::max(floor, ranges.start());
  ceiling = std::min(ceiling, ranges.limit());

  auto fits = [&](uintptr_t from, uintptr_t to, uintptr_t &found) {
    from = std::max(from, floor);
    to = std::min(to, ceiling);
    if (from >= to) {
      return false;
    }
    auto candidate = (from + alignment - 1) & ~(alignment - 1);
    if ((candidate < from) || (candidate >= to) || (to - candidate < size)) {
      return false;
    }
    found = candidate;
    return true;
  };

  uintptr_t found = 0;
  auto cursor = ranges.start();
  for (const auto &span : ranges) {
    if (fits(cursor, span.start, found)) {
      return found;
    }
    if (gap > ranges.limit() - span.limit) {
      return 0;
    }
    cursor = span.limit + gap;
  }

  return fits(cursor, ranges.limit(), found) ? found : 0;
}

// Placement from a cursor, falling back below it and then past the ceiling, on a layout small
// enough to work out by hand.
void checkFallbacks() {
  Ranges ranges;
  ranges.reset(0x10000, 0x100000);

  expect(ranges.allocate(kPage, kPage, kPage, 1, 0x50000, 0x80000) == 0x50000,
         "Range allocator: the first placement is not at the cursor");
  expect(ranges.allocate(kPage, kPage, kPage, 2, 0x50000, 0x80000) == 0x52000,
         "Range allocator: the second placement is not a gap after the first");

  // Nothing above the cursor has room below the ceiling, so the lowest hole below it.
  expect(ranges.allocate(0x30000, kPage, kPage, 3, 0x50000, 0x80000) == 0x10000,
         "Range allocator: a placement too large above the cursor did not wrap");

  // Nothing below the ceiling has room at all, so the lowest hole anywhere.
  expect(ranges.allocate(0x40000, kPage, kPage, 4, 0x50000, 0x80000) == 0x54000,
         "Range allocator: a placement too large below the ceiling did not go past it");

  expect(ranges.findFree(kPage, kPage, kPage, 0x50800, 0x100000) == 0x95000,
         "Range allocator: a floor inside a span did not move past it");
  expect(ranges.findFree(kPage, kPage, kPage, 0x41000, 0x50000) == 0x41000,
         "Range allocator: a hole starting at the floor was missed");
  expect(!ranges.findFree(0x10000, kPage, kPage, 0x41000, 0x50000),
         "Range allocator: a placement crossed the ceiling");
  expect(ranges.findFree(kPage, kPage, 0x10000, 0x95000, 0x100000) == 0xa0000,
         "Range allocator: an aligned placement from a floor is misaligned");
}

// The tree's answer against the walk's, on layouts with enough spans for the summaries to prune.
void checkAgainstWalk() {
  Ranges ranges;
  ranges.reset(0x10000, 0x10000000);

  // A fixed generator, so a failure reproduces.
  uint64_t state = 0x9e3779b97f4a7c15;
  auto next = [&state] {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };

  for (size_t i = 0; i < 300; ++i) {
    auto start = 0x10000 + (next() % 0x3000) * kPage;
    auto pages = 1 + next() % 8;
    (void)ranges.allocateAt(start, pages * kPage, i);
  }

  for (size_t i = 0; i < 2000; ++i) {
    auto size = (1 + next() % 24) * kPage;
    auto alignment = kPage << (next() % 5);
    auto floor = 0x10000 + (next() % 0x3400) * kPage;
    auto ceiling = floor + (next() % 0x1000) * kPage;
    auto expected = walkedFree(ranges, size, kPage, alignment, floor, ceiling);
    expect(ranges.findFree(size, kPage, alignment, floor, ceiling) == expected,
           "Range allocator: a bounded search disagrees with walking the holes");
  }
}
} // namespace

void rangeAllocatorSelfTest() {
  checkFallbacks();
  checkAgainstWalk();
}
} // namespace desktop::kernel
#endif
