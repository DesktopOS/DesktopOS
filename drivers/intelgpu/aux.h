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

#include <cstdint>
#include <span>
#include <vector>

namespace desktop::intel_gpu {

// Port A's DisplayPort AUX channel, as Linux's intel_dp_aux.c drives it on Xe2LPD and later: up
// to 20 bytes sent and received through five data registers, the control register started with
// the power request kept set, done polled, and deferrals and timeouts retried. Native AUX reaches
// the panel's DPCD, and I2C over AUX its EDID at 0x50. The panel must have power or VDD forced
// (PanelPower) for it to answer.
class AuxChannel {
public:
  explicit AuxChannel(const Mmio &mmio) : mmio_(mmio) {}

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

private:
  // One request: the header and `data` sent, the reply's bytes received into `reply`, whose first
  // is the reply code. The number received, or -1 if the channel never finished.
  int transfer(std::span<const uint8_t> send, std::span<uint8_t> reply);
  // A native or I2C request with its replies' deferrals retried, as drm_dp_dpcd_access and
  // drm_dp_i2c_do_msg do. `command` is the request's high nibble.
  bool request(uint8_t command, uint32_t address, std::span<uint8_t> data, bool write);
  bool i2cRead(uint8_t address, uint8_t offset, std::span<uint8_t> into, bool segment, uint8_t at);

  const Mmio &mmio_;
  uint32_t status_ = 0;
};

// The DPCD addresses the driver reads and writes (drm_dp.h).
namespace dpcd {
inline constexpr uint32_t kRevision = 0x000;
inline constexpr uint32_t kMaxLinkRate = 0x001;
inline constexpr uint32_t kMaxLaneCount = 0x002;
inline constexpr uint32_t kMaxDownspread = 0x003;
inline constexpr uint32_t kDownstreamPort = 0x007;
inline constexpr uint32_t kTrainingInterval = 0x00e;
inline constexpr uint32_t kSupportedLinkRates = 0x010;
inline constexpr uint32_t kAlpmCapabilities = 0x02e;
inline constexpr uint32_t kLinkBandwidth = 0x100;
inline constexpr uint32_t kLaneCount = 0x101;
inline constexpr uint32_t kTrainingPattern = 0x102;
inline constexpr uint32_t kTrainingLane0 = 0x103;
inline constexpr uint32_t kDownspreadControl = 0x107;
inline constexpr uint32_t kChannelCoding = 0x108;
inline constexpr uint32_t kLinkRateSet = 0x115;
inline constexpr uint32_t kReceiverAlpm = 0x116;
inline constexpr uint32_t kLaneStatus = 0x202;
inline constexpr uint32_t kAdjustRequest = 0x206;
inline constexpr uint32_t kSourceOui = 0x300;
inline constexpr uint32_t kSetPower = 0x600;
inline constexpr uint32_t kEdpRevision = 0x700;
inline constexpr uint32_t kExtendedCapabilities = 0x2200;

inline constexpr uint8_t kPowerD0 = 1;
inline constexpr uint8_t kPowerD3 = 2;
// DOWNSPREAD_CTRL: the sink ignores the MSA's timing, which variable refresh needs.
inline constexpr uint8_t kMsaTimingIgnore = 0x80;
// DPCD 007h: the sink can ignore it (DP_MSA_TIMING_PAR_IGNORED).
inline constexpr uint8_t kMsaTimingIgnorable = 0x40;
inline constexpr uint8_t kCoding8b10b = 1;
inline constexpr uint8_t kEnhancedFraming = 0x80;
inline constexpr uint8_t kScramblingDisable = 0x20;
} // namespace dpcd
} // namespace desktop::intel_gpu
