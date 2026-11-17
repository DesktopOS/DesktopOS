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
// written byte by byte and started, the status polled, and the reply read back. Native AUX reaches
// a sink's DPCD, and I2C over AUX its EDID.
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

  // Over I2C, writes `offset` to the device at 7-bit `address`, then reads `into.size()` bytes
  // from it, as a sink's EDID is read at 0x50. True if every request was acknowledged.
  bool readI2c(uint8_t address, uint8_t offset, std::span<uint8_t> into);

  // How the last attempt of the last read or write ended, for a report.
  Result last() const { return last_; }
  static const char *describe(Result result);

private:
  Register reg(const Register &first) const;
  bool acquire();
  void release();
  // One attempt with the request's `command` nibble: submit_channel_request, get_channel_status
  // and read_channel_reply. `replied` is the number of data bytes the sink returned.
  Result transfer(uint8_t command, uint32_t address, std::span<uint8_t> data, size_t &replied);
  bool transferWithRetries(bool write, uint32_t address, std::span<uint8_t> data);
  bool i2cRequest(uint8_t command, uint8_t address, std::span<uint8_t> data);

  const Mmio &mmio_;
  unsigned instance_;
  Result last_ = Result::kAck;
};
} // namespace desktop::amdgpu
