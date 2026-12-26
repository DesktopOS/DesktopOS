/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel C10 and C20 PHYs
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
#include <functional>
#include <span>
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

// A C20 PHY PLL's settings for one DisplayPort rate, Linux's mtl_c20_dp_* tables (intel_cx0_phy.c):
// the words of its transmitter, common and MPLLB contexts, which its SRAM holds, and the rate as
// the vendor register that applies them counts it. The clock is not spread.
struct C20Pll {
  uint32_t rateKhz;
  uint8_t rateIndex;
  std::array<uint16_t, 3> tx;
  std::array<uint16_t, 4> cmn;
  std::array<uint16_t, 11> mpllb;
};

inline constexpr std::array<uint16_t, 4> kC20Common = {0x0500, 0x0005, 0x0000, 0x0000};
inline constexpr C20Pll kC20[] = {
    {162000,
     0,
     {0xbe88, 0x5800, 0x0000},
     kC20Common,
     {0x50a8, 0x2120, 0xcd9a, 0xbfc1, 0x5ab8, 0x4c34, 0x2000, 0x0001, 0x6000, 0x0000, 0x0000}},
    {270000,
     1,
     {0xbe88, 0x4800, 0x0000},
     kC20Common,
     {0x308c, 0x2110, 0xcc9c, 0xbfc1, 0x4b9a, 0x3f81, 0x2000, 0x0001, 0x5000, 0x0000, 0x0000}},
    {540000,
     2,
     {0xbe88, 0x4800, 0x0000},
     kC20Common,
     {0x108c, 0x2108, 0xcc9c, 0xbfc1, 0x4b9a, 0x3f81, 0x2000, 0x0001, 0x5000, 0x0000, 0x0000}},
    {810000,
     3,
     {0xbe88, 0x4800, 0x0000},
     kC20Common,
     {0x10d2, 0x2108, 0x8d98, 0xbfc1, 0x7166, 0x5f42, 0x2000, 0x0001, 0x7800, 0x0000, 0x0000}},
};

// The PLL for `rateKhz`, or null for a rate with no table.
inline const C20Pll *c20Pll(uint32_t rateKhz) {
  for (const auto &entry : kC20) {
    if (entry.rateKhz == rateKhz) {
      return &entry;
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

// The entry of a PHY's drive table a drive request selects (intel_ddi_dp_level): swing 0 with
// pre-emphasis 0 to 3 are 0 to 3, swing 1 with 0 to 2 are 4 to 6, swing 2 with 0 and 1 are 7 and 8,
// and swing 3 is 9.
inline unsigned driveLevel(uint8_t drive) {
  constexpr unsigned kFirst[] = {0, 4, 7, 9};
  auto swing = drive & kSwingMask;
  auto preemphasis = (drive & kPreemphasisMask) >> kPreemphasisShift;
  return kFirst[swing] + std::min<unsigned>(preemphasis, 3 - swing);
}

// One of those tables' entries: swing, pre-cursor and post-cursor.
struct Translation {
  uint8_t swing;
  uint8_t preCursor;
  uint8_t postCursor;
};

// The PHY behind a port, driven over its message bus as Linux's intel_cx0_phy.c drives it on
// display 30, with no lane reversal and no spread spectrum: the lanes' power states, the PLL, and
// each lane's drive levels. A PHY lane carries two of the link's.
class Phy {
public:
  Phy(const Phy &) = delete;
  Phy &operator=(const Phy &) = delete;
  virtual ~Phy() = default;

  // intel_cx0pll_disable: both lanes into their power-gated state and the PLL and its clocks off.
  void disablePll();

  // Whether the PLL runs, as firmware may have left it.
  bool pllEnabled() const;

  // intel_cx0_phy_set_signal_levels: each of `lanes` lanes' swing and cursors from its drive
  // request.
  virtual void setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) = 0;

  // How many message bus transactions failed after their retries, for the log.
  unsigned failures() const { return failures_; }

protected:
  static constexpr unsigned kBothLanes = 0x3;

  Phy(const Mmio &mmio, const reg::Port &port, uint8_t disabledState)
      : mmio_(mmio), block_(port.block), clockFrequency_(port.clockFrequency),
        disabledState_(disabledState) {}

  // intel_cx0pll_enable: the port clock's request and forwarded clock, the lanes taken out of
  // reset into the ready state, `program` for the PLL's settings and the transmitters the link
  // leaves off, the DDI's link symbol clock set, and the PLL started and locked. False, with
  // `failure` saying which step, if a step did not complete.
  bool startPll(uint32_t rateKhz, const std::function<void()> &program, std::string &failure);
  // The transmitters `disables` names off, bit 0 the first, and the others on.
  void setTransmitters(uint8_t disables);
  // The drive levels of the lanes the display has, from `table`.
  void setLevels(std::span<const Translation> table, const std::array<uint8_t, 4> &drive,
                 uint8_t lanes);

  void programTimers();
  uint8_t read(unsigned lane, uint16_t address);
  void write(unsigned lane, uint16_t address, uint8_t value, bool committed);
  // On each lane in `lanes` (bit 0 lane 0, bit 1 lane 1), clears `clear` and sets `set` if that
  // changes the value.
  void modify(unsigned lanes, uint16_t address, uint8_t clear, uint8_t set, bool committed);

  // The PHY lanes that are the display's.
  unsigned owned_ = kBothLanes;

private:
  uint32_t control(unsigned lane) const { return block_ + reg::kMessageControl + 4 * lane; }
  uint32_t status(unsigned lane) const { return block_ + reg::kMessageStatus + 4 * lane; }
  void resetBus(unsigned lane);
  bool readOnce(unsigned lane, uint16_t address, uint8_t &value);
  bool writeOnce(unsigned lane, uint16_t address, uint8_t value, bool committed);
  // intel_cx0_powerdown_change_sequence on both lanes.
  bool powerDown(uint8_t state);

  const Mmio &mmio_;
  uint32_t block_;
  uint32_t clockFrequency_;
  uint8_t disabledState_;
  unsigned failures_ = 0;
};

// The C10 PHY behind port A, for an eDP link.
class C10Phy final : public Phy {
public:
  C10Phy(const Mmio &mmio, const reg::Port &port);

  // The PLL started with `pll`'s settings for a link of `lanes` lanes, as startPll says.
  bool enablePll(const C10Pll &pll, uint8_t lanes, std::string &failure);

  // With the TX voltage boost and termination an eDP link takes.
  void setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) override;
};

// The C20 PHY behind a Type-C port, for a DisplayPort link in alternate mode.
class C20Phy final : public Phy {
public:
  C20Phy(const Mmio &mmio, const reg::Port &port);

  // How many of the link's lanes the cable gives the display: with two, the PHY's second lane is
  // USB's, and is left alone.
  void setMaxLanes(uint8_t lanes) { owned_ = (lanes > 2) ? kBothLanes : 0x1; }

  bool enablePll(const C20Pll &pll, uint8_t lanes, std::string &failure);
  void setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) override;

private:
  // intel_c20_sram_write.
  void writeSram(uint16_t address, uint16_t value);
};
} // namespace desktop::intel_gpu
