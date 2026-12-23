/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a stream has queued on an endpoint
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

// The order a stream's transfers run in (usb.capnp's startStream), and which finished blocks its
// events add up to. The controller reports an isochronous transfer it ran, and may say nothing of
// one it missed until the next it runs (xHCI 1.2, 4.10.3.2), so what was queued ahead of a transfer
// that has an event is over too. Pure bookkeeping, tested on the build machine.
namespace desktop::xhci {

// What one transfer brought: `length` bytes, or nothing because it was missed or failed.
struct StreamPacket {
  uint32_t length = 0;
  bool lost = false;

  bool operator==(const StreamPacket &) const = default;
};

// A block of transfers that are all over, in order.
struct FinishedBlock {
  size_t block = 0;
  std::vector<StreamPacket> packets;
};

class StreamSchedule {
public:
  // A block's transfers were queued, whose transfer request blocks are at `transfers`.
  void queued(size_t block, const std::vector<uint64_t> &transfers) {
    auto &entry = blocks_.emplace_back();
    entry.block = block;
    entry.transfers = transfers;
    entry.packets.reserve(transfers.size());
  }

  // The transfer at `transfer` ended with `packet`, and everything queued before it that had not
  // was missed. Answers the blocks that finished, oldest first: none for an address that is not
  // queued, such as an event for a transfer already counted as missed.
  std::vector<FinishedBlock> ended(uint64_t transfer, StreamPacket packet) {
    size_t block = 0;
    size_t index = 0;
    for (; block < blocks_.size(); ++block) {
      const auto &entry = blocks_[block];
      auto from = entry.transfers.begin() + static_cast<ptrdiff_t>(entry.packets.size());
      auto found = std::find(from, entry.transfers.end(), transfer);
      if (found != entry.transfers.end()) {
        index = static_cast<size_t>(found - entry.transfers.begin());
        break;
      }
    }
    if (block == blocks_.size()) {
      return {};
    }

    for (size_t earlier = 0; earlier < block; ++earlier) {
      blocks_[earlier].packets.resize(blocks_[earlier].transfers.size(), {0, true});
    }
    auto &entry = blocks_[block];
    entry.packets.resize(index, {0, true});
    entry.packets.push_back(packet);

    std::vector<FinishedBlock> finished;
    while (!blocks_.empty() &&
           (blocks_.front().packets.size() == blocks_.front().transfers.size())) {
      finished.push_back({blocks_.front().block, std::move(blocks_.front().packets)});
      blocks_.pop_front();
    }
    return finished;
  }

  size_t blocks() const { return blocks_.size(); }

private:
  struct Entry {
    size_t block = 0;
    std::vector<uint64_t> transfers;
    std::vector<StreamPacket> packets;
  };
  std::deque<Entry> blocks_;
};

// The last fields of an isochronous transfer descriptor (xHCI 1.2, 4.11.2.3): how many bursts its
// packets take, less one, and how many packets are in the last burst, less one. `burst` is the
// endpoint context's Max Burst Size, itself less one.
struct IsochronousBursts {
  uint32_t count = 0;
  uint32_t last = 0;
};

inline IsochronousBursts isochronousBursts(uint32_t length, uint32_t maxPacket, uint32_t burst) {
  auto packets = std::max<uint32_t>(1, (length + maxPacket - 1) / std::max<uint32_t>(1, maxPacket));
  auto perBurst = burst + 1;
  return {(packets + perBurst - 1) / perBurst - 1, (packets - 1) % perBurst};
}
} // namespace desktop::xhci
