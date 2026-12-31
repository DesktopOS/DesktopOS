/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What may be written of a Mac's SSD
 *   Desktop Drivers
 **********************************************************/
#include "guard.h"

#include "../../services/volumes/guidtable.h"

#include <algorithm>
#include <desktop/partition_types.h>
#include <string>
#include <utility>

namespace desktop::nvme {
uint32_t WriteGuard::tableBlocks(uint32_t blockSize) {
  constexpr uint32_t kMostBytes = volumes::kGptMaxEntryCount * volumes::kGptMaxEntrySize;
  return 1 + (kMostBytes + blockSize - 1) / blockSize;
}

bool WriteGuard::read(const uint8_t *table, uint32_t blockSize, uint64_t diskBlocks) {
  allowed_.clear();
  volumes::ArrayShape shape;
  const auto *entries = table + blockSize;
  if (!volumes::checkHeader(table, blockSize, diskBlocks, kTableStart, shape) ||
      !volumes::checkArray(table, entries, shape)) {
    return false;
  }
  auto firstUsable = volumes::readLittle64(table + volumes::kGptFirstUsableOffset);
  auto lastUsable = volumes::readLittle64(table + volumes::kGptLastUsableOffset);
  if ((firstUsable < kTableStart + tableBlocks(blockSize)) || (lastUsable >= diskBlocks)) {
    return false;
  }

  std::vector<Range> all;
  std::vector<Range> ours;
  std::vector<Range> starting;
  for (uint32_t index = 0; index < shape.count; ++index) {
    const auto *entry = entries + size_t{index} * shape.size;
    if (std::all_of(entry, entry + volumes::kGptTypeSize, [](uint8_t byte) { return !byte; })) {
      continue;
    }
    Range range{volumes::readLittle64(entry + volumes::kGptFirstBlockOffset),
                volumes::readLittle64(entry + volumes::kGptLastBlockOffset)};
    if ((range.first < firstUsable) || (range.last > lastUsable) || (range.last < range.first)) {
      return false;
    }
    all.push_back(range);

    auto type = volumes::guidText(entry);
    if (type == kSystemPartitionType) {
      starting.push_back(range);
    }
    if ((type == kSystemPartitionType) || (type == kVolumePartitionType)) {
      ours.push_back(range);
    }
  }

  std::sort(all.begin(), all.end(),
            [](const Range &left, const Range &right) { return left.first < right.first; });
  for (size_t index = 1; index < all.size(); ++index) {
    if (all[index].first <= all[index - 1].last) {
      return false;
    }
  }

  // An EFI system partition says nothing of whose it is, so it takes a system to start from it.
  if (!starting.empty()) {
    for (uint32_t index = 0; index < shape.count; ++index) {
      const auto *entry = entries + size_t{index} * shape.size;
      if (volumes::guidText(entry) == kEfiPartitionType) {
        ours.push_back({volumes::readLittle64(entry + volumes::kGptFirstBlockOffset),
                        volumes::readLittle64(entry + volumes::kGptLastBlockOffset)});
      }
    }
  }
  allowed_ = std::move(ours);
  return true;
}

bool WriteGuard::allows(uint64_t first, uint64_t count) const {
  return count && std::any_of(allowed_.begin(), allowed_.end(), [&](const Range &range) {
           return (first >= range.first) && (first <= range.last) &&
                  (count - 1 <= range.last - first);
         });
}
} // namespace desktop::nvme
