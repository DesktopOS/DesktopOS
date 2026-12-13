/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's I/O APIC
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "state.h"
#include <functional>
#include <stdint.h>

namespace desktop::machines::monitor {

// The I/O APIC, through which the devices interrupt: its registers, and a route from each pin to a
// processor's vector. Every interrupt is an edge, since the kernel's interrupt controllers take no
// other (kernel/guests.md#interrupts). An edge on a masked pin is kept and delivered when the pin
// is unmasked, so that one raised while Linux moves an interrupt is not lost. Used under the
// machine's lock.
class IoApic {
public:
  static constexpr unsigned kPins = 24;

  // `deliver` raises a vector in the processor with the APIC ID given.
  IoApic(uint8_t id, std::function<void(uint32_t processor, uint8_t vector)> deliver);

  uint32_t read(uint64_t offset);
  void write(uint64_t offset, uint32_t value);

  // A device's edge on `pin`.
  void raise(unsigned pin);

  // Its registers, and the edges it keeps, in a saved guest.
  void save(Saved &saved) const;
  bool load(Loaded &loaded);

private:
  void deliver(unsigned pin);

  std::function<void(uint32_t, uint8_t)> deliver_;
  uint32_t id_;
  uint32_t selected_ = 0;
  uint64_t entries_[kPins];
  bool pending_[kPins] = {};
};
} // namespace desktop::machines::monitor
