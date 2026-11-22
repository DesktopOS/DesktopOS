/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The ranges a discard names
 *   Desktop Block Driver Library
 **********************************************************/
#pragma once
#include "window.h"
#include <algorithm>
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <vector>

// Block.discard names a list of ranges (drivers/block.capnp). Drivers check the list the same way
// and give the device as many of its ranges at once as one command takes.
namespace desktop::block {

// The most ranges one Block.discard names.
constexpr size_t kMostDiscardRanges = 256;

// `count` blocks from `first`, in the device's numbering.
struct Range {
  uint64_t first = 0;
  uint64_t count = 0;
};

// Checks a discard's ranges against the connection they arrive on and gives them in the device's
// numbering in `into`: kInvalid for none, more than kMostDiscardRanges or one of no blocks, and
// whatever Window::place answers for one it cannot place. The caller has already refused a device
// or window that takes no discards.
template <typename Ranges>
SystemCallError placeDiscards(const Ranges &ranges, const Window &window, uint64_t deviceBlocks,
                              std::vector<Range> &into) {
  if (!ranges.size() || (ranges.size() > kMostDiscardRanges)) {
    return SystemCallError::kInvalid;
  }

  into.clear();
  into.reserve(ranges.size());
  for (auto range : ranges) {
    auto count = range.getCount();
    if (!count) {
      return SystemCallError::kInvalid;
    }

    uint64_t at = 0;
    if (auto status = window.place(range.getBlock(), count, deviceBlocks, true, at);
        status != SystemCallError::kSuccess) {
      return status;
    }
    into.push_back({at, count});
  }

  return SystemCallError::kSuccess;
}

// Lays the ranges out for one command, in order: at most `entries` pieces of at most `longest`
// blocks each, and at most `budget` blocks in all, calling `each(first, count)` for every piece.
// Returns the blocks laid out, which is what the command discards and what the call answers.
template <typename Each>
uint64_t packDiscards(const std::vector<Range> &ranges, size_t entries, uint64_t longest,
                      uint64_t budget, Each &&each) {
  uint64_t taken = 0;
  size_t used = 0;
  for (const auto &range : ranges) {
    for (uint64_t done = 0; done < range.count;) {
      if ((used == entries) || (taken == budget)) {
        return taken;
      }

      auto length = std::min({range.count - done, longest, budget - taken});
      each(range.first + done, length);
      ++used;
      done += length;
      taken += length;
    }
  }

  return taken;
}
} // namespace desktop::block
