/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display AUX channel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

namespace desktop::intel_gpu {

// A port's DisplayPort AUX channel, as Linux's intel_dp_aux.c drives it on Xe2LPD and later: up to
// 20 bytes sent and received through five data registers, the control register started with the
// power request kept set, done polled, and deferrals and timeouts retried. Native AUX reaches the
// sink's DPCD, and I2C over AUX its EDID at 0x50. The channel needs its power (setPower); the panel
// answers with its own power on or VDD forced (PanelPower), and a monitor while the display owns
// its Type-C port (TypeCPort).
class AuxChannel {
public:
  AuxChannel(const Mmio &mmio, const reg::Port &port)
      : mmio_(mmio), control_(port.block + reg::kAuxControl), data_(port.block + reg::kAuxData) {}

  // The channel's power, which Linux leaves off between uses. After it is asked for, the channel
  // takes kPowerUp to be ready.
  static constexpr std::chrono::microseconds kPowerUp{1200};
  bool powered() const;
  void setPower(bool on);

  // How often a request nothing answers is sent again, each of them five times over: 32 where a
  // sink is known to be there, as Linux does, and few where it may have gone, since each takes
  // about ten milliseconds.
  void setPatience(unsigned tries) { tries_ = tries; }

  // Up to 16 bytes of the DPCD at `address`. True if the sink acknowledged all of it.
  bool read(uint32_t address, std::span<uint8_t> into);
  bool write(uint32_t address, std::span<const uint8_t> from);
  bool write(uint32_t address, uint8_t value) { return write(address, std::span(&value, 1)); }

  // The sink's EDID, each block of it, by I2C over AUX as drm_do_get_edid reads it: the base block,
  // then the extensions it counts, through the segment pointer past the second. Empty if the base
  // block did not read.
  std::vector<uint8_t> readEdid();

  // What the last transfer's control register read when it ended, for a report.
  uint32_t lastStatus() const { return status_; }

  static constexpr unsigned kPatient = 32;

private:
  // One request: the header and `data` sent, the reply's bytes received into `reply`, whose first
  // is the reply code. The number received, or -1 if the channel never finished.
  int transfer(std::span<const uint8_t> send, std::span<uint8_t> reply);
  // A native or I2C request with its replies' deferrals retried, as drm_dp_dpcd_access and
  // drm_dp_i2c_do_msg do. `command` is the request's high nibble.
  bool request(uint8_t command, uint32_t address, std::span<uint8_t> data, bool write);
  bool i2cRead(uint8_t address, uint8_t offset, std::span<uint8_t> into, bool segment, uint8_t at);

  const Mmio &mmio_;
  uint32_t control_;
  uint32_t data_;
  unsigned tries_ = kPatient;
  uint32_t status_ = 0;
};
} // namespace desktop::intel_gpu
