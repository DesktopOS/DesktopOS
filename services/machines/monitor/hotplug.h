/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory the guest plugs in
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "virtio.h"
#include <vector>

namespace desktop::machines::monitor::virtio {

inline constexpr uint32_t kHotplugMemory = 24;

// virtio-mem (virtio 1.3, 5.15): a region of the guest's physical addresses past its memory, which
// Linux plugs in as memory a block at a time, up to the size the monitor asks for, and unplugs
// when asked for less. The region's pages are the guest's memory pageset's, so a block costs
// nothing until Linux touches it, and one unplugged is discarded. See
// services/machines.md#memory.
//
// The calls below are made under the machine's lock, as the device's registers are.
class HotplugMemory : public Device {
public:
  // The device's block. Linux plugs and unplugs whole page blocks, of 4 MiB as the port builds it,
  // two of these.
  static constexpr uint64_t kBlock = uint64_t{2} << 20;

  // `address` and `size` are the region's, which Memory maps (Memory::pluggable).
  HotplugMemory(Memory &memory, std::function<void()> raise, uint64_t address, uint64_t size);

  // Asks Linux to have `bytes` plugged, a multiple of kBlock no more than the region's size.
  void request(uint64_t bytes);
  uint64_t requested() const { return requested_; }

  // What Linux has plugged, in bytes.
  uint64_t plugged() const { return pluggedBlocks_ * kBlock; }

  uint64_t size() const { return size_; }

  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  // Carries out a request, writing the response into the chain, and says how many bytes it wrote.
  uint32_t carry(Chain &chain);

  // Whether [first, first + count) are blocks of the region.
  bool within(uint64_t first, uint64_t count) const;

  // Unplugs the blocks [first, first + count), discarding their pages.
  void unplug(uint64_t first, uint64_t count);

  uint64_t address_;
  uint64_t size_;
  uint64_t requested_ = 0;
  std::vector<bool> plugged_;
  uint64_t pluggedBlocks_ = 0;
};
} // namespace desktop::machines::monitor::virtio
