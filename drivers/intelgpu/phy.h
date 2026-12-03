/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel C10 PHY
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2023 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "registers.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace desktop::intel_gpu {

// A C10 PHY PLL's settings for one DisplayPort rate, Linux's mtl_c10_* tables (intel_cx0_phy.c),
// which carry spread spectrum in their fifth to ninth bytes.
struct C10Pll {
  uint32_t rateKhz;
  uint8_t tx;
  uint8_t cmn;
  std::array<uint8_t, 20> pll;
};

inline constexpr C10Pll kC10Edp[] = {
    {162000, 0x10, 0x21, {0xb4, 0x00, 0x30, 0x01, 0x26, 0x0c, 0x98, 0x46, 0x01, 0x01,
                          0x00, 0x00, 0xc0, 0x00, 0x00, 0x02, 0x84, 0x4f, 0xe5, 0x23}},
    {216000, 0x10, 0x21, {0x04, 0x00, 0xa2, 0x01, 0x33, 0x10, 0x75, 0xb3, 0x01, 0x01,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x85, 0x0f, 0xe6, 0x23}},
    {243000, 0x10, 0x21, {0x34, 0x00, 0xda, 0x01, 0x39, 0x12, 0xe3, 0xe9, 0x01, 0x01,
                          0x00, 0x00, 0x20, 0x00, 0x00, 0x02, 0x85, 0x8f, 0xe6, 0x23}},
    {270000, 0x10, 0x21, {0xf4, 0x00, 0xf8, 0x00, 0x20, 0x0a, 0x29, 0x10, 0x01, 0x01,
                          0x00, 0x00, 0xa0, 0x00, 0x00, 0x01, 0x84, 0x4f, 0xe5, 0x23}},
    {324000, 0x10, 0x21, {0xb4, 0x00, 0x30, 0x01, 0x26, 0x0c, 0x98, 0x46, 0x01, 0x01,
                          0x00, 0x00, 0xc0, 0x00, 0x00, 0x01, 0x85, 0x4f, 0xe6, 0x23}},
    {432000, 0x10, 0x21, {0x04, 0x00, 0xa2, 0x01, 0x33, 0x10, 0x75, 0xb3, 0x01, 0x01,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x85, 0x0f, 0xe6, 0x23}},
    {540000, 0x10, 0x21, {0xf4, 0x00, 0xf8, 0x00, 0x20, 0x0a, 0x29, 0x10, 0x01, 0x01,
                          0x00, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x84, 0x4f, 0xe5, 0x23}},
    {675000, 0x10, 0x21, {0xb4, 0x00, 0x3e, 0x01, 0xa8, 0x0c, 0x33, 0x54, 0x01, 0x01,
                          0x00, 0x00, 0xc8, 0x00, 0x00, 0x00, 0x85, 0x8f, 0xe6, 0x23}},
    {810000, 0x10, 0x21, {0x34, 0x00, 0x84, 0x01, 0x30, 0x0f, 0x3d, 0x98, 0x01, 0x01,
                          0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x84, 0x0f, 0xe5, 0x23}},
};

// The PLL for `rateKhz` without spread spectrum, as intel_c10pll_update_pll leaves a table when
// the panel takes none: its fifth to ninth bytes zero. Null for a rate with no table.
inline const C10Pll *c10Pll(uint32_t rateKhz, C10Pll &without) {
  for (const auto &entry : kC10Edp) {
    if (entry.rateKhz == rateKhz) {
      without = entry;
      for (size_t at = 4; at <= 8; ++at) {
        without.pll[at] = 0;
      }
      return &without;
    }
  }
  return nullptr;
}

// A DisplayPort lane's drive request, as TRAINING_LANEx_SET holds it: the voltage swing level in
// bits 1:0 and the pre-emphasis level in bits 4:3, with their maximum-reached flags.
inline constexpr uint8_t kSwingMask = 0x03;
inline constexpr uint8_t kSwingMaxReached = 0x04;
inline constexpr uint8_t kPreemphasisShift = 3;
inline constexpr uint8_t kPreemphasisMask = 0x18;
inline constexpr uint8_t kPreemphasisMaxReached = 0x20;

// The entry of mtl_c10_trans_dp14 a drive request selects (intel_ddi_dp_level): swing 0 with
// pre-emphasis 0 to 3 are 0 to 3, swing 1 with 0 to 2 are 4 to 6, swing 2 with 0 and 1 are 7 and 8,
// and swing 3 is 9.
inline unsigned c10Level(uint8_t drive) {
  constexpr unsigned kFirst[] = {0, 4, 7, 9};
  auto swing = drive & kSwingMask;
  auto preemphasis = (drive & kPreemphasisMask) >> kPreemphasisShift;
  return kFirst[swing] + std::min<unsigned>(preemphasis, 3 - swing);
}

// The C10 PHY behind port A, driven over its message bus as Linux's intel_cx0_phy.c drives it on
// display 30, for an eDP link with no lane reversal and no spread spectrum: the lanes' power
// states, the PLL, and each lane's drive levels.
class C10Phy {
public:
  explicit C10Phy(const Mmio &mmio) : mmio_(mmio) {}

  // intel_cx0pll_enable: the port clock's request and forwarded clock, the lanes taken out of
  // reset into the ready state, the PLL programmed from `pll` and its lanes past `lanes` disabled,
  // the DDI's link symbol clock set, and the PLL started and locked. False, with `failure` saying
  // which step, if a step did not complete.
  bool enablePll(const C10Pll &pll, uint8_t lanes, std::string &failure);

  // intel_cx0pll_disable: both lanes into their power-gated state and the PLL and its clocks off.
  void disablePll();

  // Whether the PLL runs, as firmware may have left it.
  bool pllEnabled() const;

  // intel_cx0_phy_set_signal_levels for eDP: the TX voltage boost and termination an eDP link
  // takes, then each of `lanes` lanes' swing and cursors from its drive request.
  void setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes);

  // How many message bus transactions failed after their retries, for the log.
  unsigned failures() const { return failures_; }

private:
  void programTimers();
  void resetBus(unsigned lane);
  bool readOnce(unsigned lane, uint16_t address, uint8_t &value);
  bool writeOnce(unsigned lane, uint16_t address, uint8_t value, bool committed);
  uint8_t read(unsigned lane, uint16_t address);
  void write(unsigned lane, uint16_t address, uint8_t value, bool committed);
  // On each lane in `lanes` (bit 0 lane 0, bit 1 lane 1), clears `clear` and sets `set` if that
  // changes the value.
  void modify(unsigned lanes, uint16_t address, uint8_t clear, uint8_t set, bool committed);
  // intel_cx0_powerdown_change_sequence on both lanes.
  bool powerDown(uint8_t state);

  const Mmio &mmio_;
  unsigned failures_ = 0;
};
} // namespace desktop::intel_gpu
