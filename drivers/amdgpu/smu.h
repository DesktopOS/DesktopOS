/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU system management unit
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <optional>

namespace desktop::amdgpu {

// The SMU's mailbox: one message at a time, with an optional argument, answered with a response
// code and, for queries, a value. The handshake is smu10_smumgr.c's: wait for the previous
// response, clear it, write the argument, write the message, and wait for the new response.
class Smu {
public:
  explicit Smu(const Mmio &mmio) : mmio_(mmio) {}

  struct Answer {
    // The SMU's response code, or zero if it gave none in time.
    uint32_t response = 0;
    // The argument register afterwards, where queries leave their result.
    uint32_t value = 0;

    bool ok() const;
  };

  // Sends one message and waits for its answer. An argument is written only when given, as amdgpu
  // does for messages that take none.
  Answer send(uint16_t message, std::optional<uint32_t> argument = std::nullopt) const;

  // Sends one message through the second mailbox, which the display clocks are set through, as
  // rv1_vbios_smu_send_msg_with_param does: clear the response, write the argument in MHz and the
  // message, and wait up to 10 ms for a response. The value is the clock the SMU set.
  Answer sendDisplay(uint16_t message, uint32_t argument) const;

  // A response code as rv_ppsmc.h names it.
  static const char *describe(uint32_t response);

private:
  // Waits for a nonzero response, returning it, or zero after the timeout.
  uint32_t awaitResponse() const;

  const Mmio &mmio_;
};
} // namespace desktop::amdgpu
