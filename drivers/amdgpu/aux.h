/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort AUX channel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <span>

namespace desktop::amdgpu {

// One DisplayPort AUX channel, driven by software as amdgpu's dce_aux.c drives it on DCN 1.0: the
// pins handed to the AUX hardware, the engine taken from the display microcontroller, one request
// written byte by byte and started, the status polled, and the reply read back. Native AUX only,
// which reaches a sink's DPCD; EDID over I2C is not needed, since the panel is already known.
class AuxChannel {
public:
  AuxChannel(const Mmio &mmio, unsigned instance) : mmio_(mmio), instance_(instance) {}

  // How the last transfer ended.
  enum class Result { kAck, kNack, kDefer, kTimeout, kInvalidReply, kDisconnected, kBusy };

  // Reads or writes up to 16 bytes of the sink's DPCD at `address`, retrying a deferral or a
  // timeout as dce_aux_transfer_with_retries does. True if the sink acknowledged the whole
  // transfer.
  bool read(uint32_t address, std::span<uint8_t> into);
  bool write(uint32_t address, std::span<const uint8_t> from);

  // How the last attempt of the last read or write ended, for a report.
  Result last() const { return last_; }
  static const char *describe(Result result);

private:
  Register reg(const Register &first) const;
  bool acquire();
  void release();
  // One attempt: submit_channel_request, get_channel_status and read_channel_reply. `replied` is
  // the number of data bytes the sink returned.
  Result transfer(bool write, uint32_t address, std::span<uint8_t> data, size_t &replied);
  bool transferWithRetries(bool write, uint32_t address, std::span<uint8_t> data);

  const Mmio &mmio_;
  unsigned instance_;
  Result last_ = Result::kAck;
};
} // namespace desktop::amdgpu
