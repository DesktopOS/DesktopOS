/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File cache reclamation self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <array>

#ifdef DBG
namespace desktop::kernel {
namespace {

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}

// What reclaimPages would take from files holding `pages` for `wanted`, given the level.
template <size_t Count>
uint64_t taken(const std::array<uint64_t, Count> &pages, uint64_t wanted, uint64_t &level) {
  std::array<CachedFile, Count> files = {};
  for (size_t i = 0; i < Count; ++i) {
    files[i].pages = pages[i];
  }

  level = cacheLevel(files, wanted);
  uint64_t total = 0;
  for (auto held : pages) {
    total += held - std::min(held, level);
  }
  return total;
}
} // namespace

// Checks that a file holding far more than the others pays for a shortage alone, and that the rest
// pay only once it holds no more than they do.
void reclaimSelfTest() {
  uint64_t level = 0;
  expect((taken<4>({1000, 100, 100, 10}, 500, level) == 500) && (level == 500),
         "Reclaiming did not take from the largest file first");
  expect((taken<4>({1000, 100, 100, 10}, 900, level) == 900) && (level == 100),
         "Reclaiming took from a file before the largest was level with it");
  expect((taken<4>({1000, 100, 100, 10}, 1050, level) == 1050) && (level == 50),
         "Reclaiming did not take evenly from files that hold the same");
  expect((taken<2>({7, 7}, 3, level) == 4) && (level == 5),
         "Reclaiming files that hold the same did not free what was wanted");
  expect((taken<2>({5, 3}, 8, level) == 8) && !level, "Reclaiming everything left some");
  expect((taken<2>({5, 3}, 100, level) == 8) && !level, "Reclaiming more than there is left some");
  expect(!cacheLevel({}, 10), "Reclaiming with nothing cached found a level");
}
} // namespace desktop::kernel
#endif
