/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory the guest plugs in
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "virtio.h"
#include <vector>

namespace desktop::vms::worker::virtio {

inline constexpr uint32_t kHotplugMemory = 24;

// virtio-mem (virtio 1.3, 5.15): a region of the guest's physical addresses past its memory, which
// Linux plugs in as memory a block at a time, up to the size the worker asks for, and unplugs
// when asked for less. The region's pages are the guest's memory pageset's, so a block costs
// nothing until Linux touches it, and one unplugged is discarded. See
// services/vms.md#memory.
//
// Linux as the port builds it says when it has run out of memory, before it kills a process for
// want of it: a feature and a field of the configuration that are DesktopOS's own.
//
// The calls below are made under the machine's lock, as the device's registers are.
class HotplugMemory : public Device {
public:
  // The device's block, and the whole page blocks, of 4 MB as the port builds it, that Linux plugs
  // and unplugs.
  static constexpr uint64_t kBlock = uint64_t{2} << 20;
  static constexpr uint64_t kPageBlock = uint64_t{4} << 20;

  // `address` and `size` are the region's, which Memory maps (Memory::pluggable).
  HotplugMemory(Memory &memory, std::function<void()> raise, uint64_t address, uint64_t size);

  // Called when Linux has run out of memory, to request more if it may have it. The processor that
  // found none waits for the call, and then reads what was requested.
  std::function<void()> exhausted;

  // Asks Linux to have `bytes` plugged, down to a multiple of kPageBlock and no more than the
  // region's size.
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
  void configure(uint64_t offset, unsigned size, uint32_t value) override;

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
} // namespace desktop::vms::worker::virtio
