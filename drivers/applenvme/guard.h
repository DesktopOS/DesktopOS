/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What may be written of a Mac's SSD
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <vector>

// The blocks of a Mac's SSD that may be written: those of the partitions made for DesktopOS, and
// once there is one of those for a system, of the EFI system partition it is started from. None,
// until a partition table says otherwise. Only macOS changes the table of a disk with Apple's
// partitions, so it is read once. See drivers/README.md#an-apple-processors-ssd.
namespace desktop::nvme {
class WriteGuard {
public:
  // The blocks the primary table is in, after the first, at most.
  static constexpr uint64_t kTableStart = 1;
  static uint32_t tableBlocks(uint32_t blockSize);

  // Reads the table: `table` is tableBlocks() blocks from kTableStart, of a disk of `diskBlocks`.
  // False, with nothing to be written, if it does not check, or if anything in it overlaps.
  bool read(const uint8_t *table, uint32_t blockSize, uint64_t diskBlocks);

  // Whether there is anything to write to.
  bool any() const { return !allowed_.empty(); }

  // Whether `count` blocks from `first` may all be written, which are then within one partition.
  bool allows(uint64_t first, uint64_t count) const;

private:
  struct Range {
    uint64_t first = 0;
    uint64_t last = 0;
  };
  std::vector<Range> allowed_;
};
} // namespace desktop::nvme
