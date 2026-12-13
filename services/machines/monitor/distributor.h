/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GIC's distributor
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "state.h"
#include <functional>
#include <stdint.h>

namespace desktop::machines::monitor {

// A GICv3 distributor, through which the devices interrupt: its registers, and a route from each
// shared interrupt to a processor. The kernel keeps the CPU interfaces and the redistributors
// (kernel/guests.md#interrupts-1), so this has only the shared interrupts, each an edge, since the
// kernel takes no other. Their pending and active state is the processors': here an edge only
// waits for its interrupt to be enabled. It has one security state, and no message interrupts.
// Used under the machine's lock.
class Distributor {
public:
  // The shared interrupts' IDs are 32 up to this.
  static constexpr unsigned kInterrupts = 96;
  static constexpr uint64_t kSize = 0x10000;

  // `deliver` raises an interrupt with a priority in the processor numbered.
  explicit Distributor(
      std::function<void(uint32_t processor, uint32_t id, uint8_t priority)> deliver);

  uint64_t read(uint64_t offset, unsigned size);
  void write(uint64_t offset, unsigned size, uint64_t value);

  // A device's edge on interrupt `id`.
  void raise(unsigned id);

  // Its registers, and the edges it keeps, in a saved guest.
  void save(Saved &saved) const;
  bool load(Loaded &loaded);

private:
  void deliver(unsigned id);
  bool enabled(unsigned id) const { return enabled_[id / 32] & (1u << (id % 32)); }

  std::function<void(uint32_t, uint32_t, uint8_t)> deliver_;
  uint32_t control_ = 0;
  uint32_t groups_[kInterrupts / 32] = {};
  uint32_t enabled_[kInterrupts / 32] = {};
  uint32_t pending_[kInterrupts / 32] = {};
  uint32_t configuration_[kInterrupts / 16] = {};
  uint8_t priorities_[kInterrupts] = {};
  uint64_t routes_[kInterrupts] = {};
};
} // namespace desktop::machines::monitor
