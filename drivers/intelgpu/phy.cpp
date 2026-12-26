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
#include "phy.h"

#include <chrono>

// Register fields and the order of each step follow Linux's intel_cx0_phy.c and
// intel_cx0_phy_regs.h (MIT); the XPS 13's trace of xe's probe has each of these writes in this
// order.
namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// XELPDP_PORT_M2P_MSGBUS_CTL and XELPDP_PORT_P2M_MSGBUS_STATUS.
constexpr uint32_t kPending = 1u << 31;
constexpr uint32_t kCommandWriteUncommitted = 1u << 27;
constexpr uint32_t kCommandWriteCommitted = 2u << 27;
constexpr uint32_t kCommandRead = 3u << 27;
constexpr uint32_t kTransactionReset = 1u << 15;
constexpr uint32_t kResponseReady = 1u << 31;
constexpr uint32_t kResponseTypeMask = 0xfu << 27;
constexpr uint32_t kReadAck = 4u << 27;
constexpr uint32_t kWriteAck = 5u << 27;
constexpr uint32_t kResponseError = 1u << 15;
constexpr auto kMessageTimeout = 2ms;
// XELPDP_PORT_MSGBUS_TIMER_VAL.
constexpr uint32_t kTimerMask = 0xffffff;
constexpr uint32_t kTimerValue = 0xa000;

// XELPDP_PORT_BUF_CTL1, _CTL2 and _CTL3.
constexpr uint32_t kSocPhyReady = 1u << 24;
constexpr uint32_t kPortReversal = 1u << 16;
constexpr uint32_t kLanePipeReset0 = 1u << 31; // lane 1's a bit lower, as the next's
constexpr uint32_t kLanePhyStatus0 = 1u << 29;
constexpr uint32_t kPowerDownUpdate = (1u << 25) | (1u << 24);
constexpr uint32_t kPowerDownStateMask = (0xfu << 20) | (0xfu << 16);
constexpr uint32_t powerDownState(uint8_t state) { return (uint32_t{state} << 20) | (state << 16); }
constexpr uint32_t kPowerStateReadyMask = 0xfu << 4;
constexpr uint32_t kPowerStateActiveMask = 0xf;
constexpr uint32_t kStaggeringMask = 0xffu << 8;
constexpr uint8_t kStateActive = 0x0; // XELPDP_P0_STATE_ACTIVE
constexpr uint8_t kStateReady = 0x2;  // XELPDP_P2_STATE_READY and _RESET
constexpr uint8_t kC10Disabled = 0x9; // XELPDP_P2PG_STATE_DISABLE
constexpr uint8_t kC20Disabled = 0xc; // XELPDP_P4PG_STATE_DISABLE

// XELPDP_PORT_CLOCK_CTL: lane 0's PLL and reference clock requests and acknowledgements, lane 1's
// four bits lower, the DDI clock's source (MAXPCLK) and the forwarded clock.
constexpr uint32_t kPllRequest0 = 1u << 31;
constexpr uint32_t kPllAck0 = 1u << 30;
constexpr uint32_t kRefclkRequest0 = 1u << 29;
constexpr uint32_t kRefclkAck0 = 1u << 28;
constexpr uint32_t onLanes(uint32_t lane0, unsigned lanes) {
  return ((lanes & 0x1) ? lane0 : 0) | ((lanes & 0x2) ? lane0 >> 4 : 0);
}
constexpr uint32_t kClockSelectMask = 0x1fu << 12;
constexpr uint32_t kClockSelectMaxPclk = 0x8u << 12;
constexpr uint32_t kForwardClockUngate = 1u << 10;
constexpr uint32_t kLane1ClockSelect = 1u << 8;
constexpr uint32_t kSscEnable = (1u << 1) | (1u << 0);

// The vendor registers of the C10, and those both PHYs have.
constexpr uint16_t pllRegister(unsigned index) { return static_cast<uint16_t>(0xc00 + index); }
constexpr uint16_t kCmn0 = 0xc20;
constexpr uint16_t kCmn3 = 0xc23;
constexpr uint16_t kTx0 = 0xc30;
constexpr uint16_t kTx1 = 0xc31;
constexpr uint16_t kVdrControl1 = 0xc70;
constexpr uint8_t kMessageBusAccess = 1u << 2;
constexpr uint8_t kMasterLane = 1u << 1;
constexpr uint8_t kUpdateConfiguration = 1u << 0;
constexpr uint16_t kCustomWidth = 0xd02;
constexpr uint8_t kCustomWidthMask = 0x3;
constexpr uint16_t kOverride = 0xd71;
constexpr uint8_t kOverrideTx1 = 1u << 0;
constexpr uint8_t kOverrideTx2 = 1u << 2;
constexpr uint8_t kLevelMask = 0x3f;
constexpr uint16_t override(unsigned lane, unsigned tx, unsigned control) {
  return static_cast<uint16_t>(0xd80 + ((lane ^ tx) * 0x10) + control);
}
constexpr uint16_t txControl(unsigned tx, unsigned control) {
  return static_cast<uint16_t>(0x400 + (tx - 1) * 0x200 + control);
}
constexpr uint8_t kDisableSingleTx = 1u << 6;
constexpr uint8_t kVboostMask = 0x7u << 5;
constexpr uint8_t kTermControlMask = 0x7u << 5;
// An eDP link's TX voltage boost and termination (intel_c10_get_tx_vboost_lvl and _term_ctl).
constexpr uint8_t kEdpVboost = 4u << 5;
constexpr uint8_t kEdpTermControl = 2u << 5;

// The C20's: its SRAM's address and data, written a byte at a time with the low data byte
// committing the word, and the rate, which protocol and which of two contexts it runs from
// (PHY_C20_VDR_CUSTOM_SERDES_RATE). A context's words go down in the SRAM from its first.
constexpr uint16_t kSramAddressHigh = 0xc03;
constexpr uint16_t kSramAddressLow = 0xc02;
constexpr uint16_t kSramDataHigh = 0xc05;
constexpr uint16_t kSramDataLow = 0xc04;
constexpr uint16_t kSerdesRate = 0xd00;
constexpr uint8_t kSerdesDisplayPort = 1u << 6;
constexpr uint8_t kSerdesMask = 0xde; // the HDMI FRL bit, DisplayPort and the rate
constexpr uint8_t kContextToggle = 1u << 0;
struct Context {
  uint16_t tx;
  uint16_t cmn;
  uint16_t mpllb;
};
constexpr Context kContextA = {0xcf2e, 0xcdaa, 0xcb5a};
constexpr Context kContextB = {0xcf2a, 0xcda5, 0xcb4e};

// mtl_c10_trans_dp14 and mtl_c20_trans_dp14.
constexpr Translation kC10Levels[] = {{26, 0, 0}, {33, 0, 6}, {38, 0, 11}, {43, 0, 19},
                                      {39, 0, 0}, {45, 0, 7}, {46, 0, 13}, {46, 0, 0},
                                      {55, 0, 7}, {62, 0, 0}};
constexpr Translation kC20Levels[] = {{20, 0, 0}, {24, 0, 4},  {30, 0, 9}, {34, 0, 14}, {29, 0, 0},
                                      {34, 0, 5}, {38, 0, 10}, {36, 0, 0}, {40, 0, 6},  {48, 0, 0}};
} // namespace

void Phy::programTimers() {
  for (unsigned lane = 0; lane < 2; ++lane) {
    mmio_.modify(block_ + reg::kMessageTimer + 4 * lane, kTimerMask, kTimerValue);
  }
}

void Phy::resetBus(unsigned lane) {
  mmio_.write(control(lane), kTransactionReset);
  (void)mmio_.spin(control(lane), kTransactionReset, 0, kMessageTimeout);
  mmio_.modify(status(lane), 0, kResponseReady | kResponseError);
}

bool Phy::readOnce(unsigned lane, uint16_t address, uint8_t &value) {
  if (!mmio_.spin(control(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(status(lane), 0, kResponseReady | kResponseError);
  mmio_.write(control(lane), kPending | kCommandRead | address);
  uint32_t response = 0;
  if (!mmio_.spin(status(lane), kResponseReady, kResponseReady, kMessageTimeout, &response) ||
      (response & kResponseError) || ((response & kResponseTypeMask) != kReadAck)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(status(lane), 0, kResponseReady | kResponseError);
  value = static_cast<uint8_t>(response >> 16);
  return true;
}

bool Phy::writeOnce(unsigned lane, uint16_t address, uint8_t value, bool committed) {
  if (!mmio_.spin(control(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(status(lane), 0, kResponseReady | kResponseError);
  mmio_.write(control(lane), kPending |
                                 (committed ? kCommandWriteCommitted : kCommandWriteUncommitted) |
                                 (uint32_t{value} << 16) | address);
  if (!mmio_.spin(control(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  if (committed) {
    uint32_t response = 0;
    if (!mmio_.spin(status(lane), kResponseReady, kResponseReady, kMessageTimeout, &response) ||
        (response & kResponseError) || ((response & kResponseTypeMask) != kWriteAck)) {
      resetBus(lane);
      return false;
    }
  } else if (mmio_.read(status(lane)) & kResponseError) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(status(lane), 0, kResponseReady | kResponseError);
  return true;
}

uint8_t Phy::read(unsigned lane, uint16_t address) {
  uint8_t value = 0;
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (readOnce(lane, address, value)) {
      return value;
    }
  }
  ++failures_;
  return 0;
}

void Phy::write(unsigned lane, uint16_t address, uint8_t value, bool committed) {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (writeOnce(lane, address, value, committed)) {
      return;
    }
  }
  ++failures_;
}

void Phy::modify(unsigned lanes, uint16_t address, uint8_t clear, uint8_t set, bool committed) {
  for (unsigned lane = 0; lane < 2; ++lane) {
    if (!(lanes & (1u << lane))) {
      continue;
    }
    auto old = read(lane, address);
    auto value = static_cast<uint8_t>((old & ~clear) | set);
    if (value != old) {
      write(lane, address, value, committed);
    }
  }
}

bool Phy::powerDown(uint8_t state) {
  mmio_.modify(block_ + reg::kPortBuffer2, kPowerDownStateMask, powerDownState(state));
  for (unsigned lane = 0; lane < 2; ++lane) {
    if (!mmio_.spin(control(lane), kPending, 0, kMessageTimeout)) {
      resetBus(lane);
    }
  }
  mmio_.modify(block_ + reg::kPortBuffer2, kPowerDownUpdate, kPowerDownUpdate);
  return mmio_.spin(block_ + reg::kPortBuffer2, kPowerDownUpdate, 0, 2ms);
}

bool Phy::startPll(uint32_t rateKhz, const std::function<void()> &program, std::string &failure) {
  const auto buffer1 = block_ + reg::kPortBuffer1;
  const auto buffer2 = block_ + reg::kPortBuffer2;
  const auto clock = block_ + reg::kPortClock;
  programTimers();

  // intel_program_port_clock_ctl: no lane reversal, which a Type-C cable's flip is not, the DDI
  // clock from the PLL's MAXPCLK, the forwarded clock ungated, and no spread spectrum.
  mmio_.modify(buffer1, kPortReversal, 0);
  mmio_.modify(clock, kLane1ClockSelect | kForwardClockUngate | kClockSelectMask | kSscEnable,
               kForwardClockUngate | kClockSelectMaxPclk);

  // intel_cx0_phy_lane_reset: out of SOC reset, the display's lanes' pipes reset, lane 0's
  // reference clock requested, both lanes reset into their ready state, the ready and active states
  // set, and the lanes let out of reset.
  auto pipeReset = kLanePipeReset0 | ((owned_ & 0x2) ? kLanePipeReset0 >> 1 : 0);
  auto phyStatus = kLanePhyStatus0 | ((owned_ & 0x2) ? kLanePhyStatus0 >> 1 : 0);
  if (!mmio_.spin(buffer1, kSocPhyReady, kSocPhyReady, 10ms)) {
    failure = "the PHY did not leave SOC reset";
    return false;
  }
  mmio_.modify(buffer2, pipeReset, pipeReset);
  if (!mmio_.spin(buffer2, phyStatus, phyStatus, 10ms)) {
    failure = "the PHY's lanes did not enter reset";
    return false;
  }
  mmio_.modify(clock, onLanes(kRefclkRequest0, owned_), kRefclkRequest0);
  if (!mmio_.spin(clock, onLanes(kRefclkAck0, owned_), kRefclkAck0, 10ms)) {
    failure = "the PHY's reference clock was not acknowledged";
    return false;
  }
  if (!powerDown(kStateReady)) {
    failure = "the PHY's lanes did not reset";
    return false;
  }
  mmio_.modify(buffer2, kPowerStateReadyMask, uint32_t{kStateReady} << 4);
  mmio_.modify(block_ + reg::kPortBuffer3, kPowerStateActiveMask | kStaggeringMask, kStateActive);
  mmio_.modify(buffer2, pipeReset, 0);
  if (!mmio_.spin(buffer2, phyStatus, 0, 15ms)) {
    failure = "the PHY's lanes did not leave reset";
    return false;
  }
  if (!powerDown(kStateReady)) {
    failure = "the PHY's lanes did not become ready";
    return false;
  }

  program();

  // The DDI's link symbol clock, then lane 0's PLL requested and locked.
  mmio_.write(clockFrequency_, rateKhz);
  mmio_.modify(clock, onLanes(kPllRequest0, kBothLanes), kPllRequest0);
  if (!mmio_.spin(clock, onLanes(kPllAck0, kBothLanes), kPllAck0, 3200us)) {
    failure = "the PHY's PLL did not lock";
    return false;
  }
  return true;
}

void Phy::setTransmitters(uint8_t disables) {
  for (unsigned index = 0; index < 4; ++index) {
    auto tx = index % 2 + 1;
    auto lane = index / 2;
    modify(owned_ & (1u << lane), txControl(tx, 2), kDisableSingleTx,
           (disables & (1u << index)) ? kDisableSingleTx : 0, true);
  }
}

void Phy::disablePll() {
  const auto clock = block_ + reg::kPortClock;
  programTimers();
  (void)powerDown(disabledState_);
  mmio_.modify(clock, onLanes(kPllRequest0 | kRefclkRequest0, kBothLanes), 0);
  mmio_.write(clockFrequency_, 0);
  (void)mmio_.spin(clock, onLanes(kPllAck0 | kRefclkAck0, kBothLanes), 0, 1ms);
  mmio_.modify(clock, kClockSelectMask, 0);
  mmio_.modify(clock, kForwardClockUngate, 0);
}

bool Phy::pllEnabled() const { return mmio_.read(block_ + reg::kPortClock) & kPllRequest0; }

void Phy::setLevels(std::span<const Translation> table, const std::array<uint8_t, 4> &drive,
                    uint8_t lanes) {
  for (unsigned index = 0; index < lanes; ++index) {
    const auto &entry = table[driveLevel(drive[index])];
    auto lane = index / 2;
    auto tx = index % 2;
    auto on = owned_ & (1u << lane);
    modify(on, override(lane, tx, 0), kLevelMask, entry.preCursor, true);
    modify(on, override(lane, tx, 1), kLevelMask, entry.swing, true);
    modify(on, override(lane, tx, 2), kLevelMask, entry.postCursor, true);
  }
  modify(owned_, kOverride, 0, kOverrideTx1 | kOverrideTx2, true);
}

C10Phy::C10Phy(const Mmio &mmio, const reg::Port &port) : Phy(mmio, port, kC10Disabled) {}

bool C10Phy::enablePll(const C10Pll &pll, uint8_t lanes, std::string &failure) {
  auto program = [&] {
    // intel_c10_pll_program: the PLL's twenty bytes on the master lane, committed every fourth, its
    // common and TX settings, the custom width zero on both lanes, and the configuration updated.
    modify(kBothLanes, kVdrControl1, 0, kMessageBusAccess, true);
    for (unsigned index = 0; index < pll.pll.size(); ++index) {
      write(0, pllRegister(index), pll.pll[index], (index % 4) == 0);
    }
    write(0, kCmn0, pll.cmn, true);
    write(0, kTx0, pll.tx, true);
    modify(kBothLanes, kCustomWidth, kCustomWidthMask, 0, true);
    modify(0x1, kVdrControl1, 0, kUpdateConfiguration | kMasterLane, true);

    // intel_cx0_program_phy_lane: the TX lanes past the link's disabled.
    modify(kBothLanes, kVdrControl1, 0, kMessageBusAccess, true);
    setTransmitters(static_cast<uint8_t>((0xfu << lanes) & 0xf));
    modify(kBothLanes, kVdrControl1, 0, kUpdateConfiguration, true);
  };
  return startPll(pll.rateKhz, program, failure);
}

void C10Phy::setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) {
  programTimers();
  modify(kBothLanes, kVdrControl1, 0, kMessageBusAccess, true);
  modify(kBothLanes, kCmn3, kVboostMask, kEdpVboost, false);
  modify(kBothLanes, kTx1, kTermControlMask, kEdpTermControl, true);
  setLevels(kC10Levels, drive, lanes);
  modify(kBothLanes, kVdrControl1, 0, kUpdateConfiguration, true);
}

C20Phy::C20Phy(const Mmio &mmio, const reg::Port &port) : Phy(mmio, port, kC20Disabled) {}

void C20Phy::writeSram(uint16_t address, uint16_t value) {
  write(0, kSramAddressHigh, static_cast<uint8_t>(address >> 8), false);
  write(0, kSramAddressLow, static_cast<uint8_t>(address), false);
  write(0, kSramDataHigh, static_cast<uint8_t>(value >> 8), false);
  write(0, kSramDataLow, static_cast<uint8_t>(value), true);
}

bool C20Phy::enablePll(const C20Pll &pll, uint8_t lanes, std::string &failure) {
  auto program = [&] {
    // intel_c20_pll_program: the settings into the context not in use, the custom width zero and
    // the rate on the display's lanes, then the contexts swapped.
    auto useA = read(0, kSerdesRate) & kContextToggle;
    const auto &context = useA ? kContextA : kContextB;
    auto fill = [this](uint16_t first, std::span<const uint16_t> words) {
      for (size_t index = 0; index < words.size(); ++index) {
        writeSram(static_cast<uint16_t>(first - index), words[index]);
      }
    };
    fill(context.tx, pll.tx);
    fill(context.cmn, pll.cmn);
    fill(context.mpllb, pll.mpllb);
    modify(owned_, kCustomWidth, kCustomWidthMask, 0, true);
    modify(owned_, kSerdesRate, kSerdesMask,
           static_cast<uint8_t>(kSerdesDisplayPort | (pll.rateIndex << 1)), true);
    modify(owned_, kSerdesRate, kContextToggle, useA ? 0 : kContextToggle, true);

    // intel_cx0_program_phy_lane: the TX lanes past the link's disabled, and in alternate mode a
    // link of one lane is on the first PHY lane's second transmitter.
    auto disables = static_cast<uint8_t>((0xfu << lanes) & 0xf);
    if (lanes == 1) {
      disables = static_cast<uint8_t>((disables & ~0x3) | 0x1);
    }
    setTransmitters(disables);
  };
  return startPll(pll.rateKhz, program, failure);
}

void C20Phy::setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) {
  programTimers();
  setLevels(kC20Levels, drive, lanes);
}
} // namespace desktop::intel_gpu
