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
#include "phy.h"

#include <algorithm>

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
constexpr uint32_t kLanePipeReset = (1u << 31) | (1u << 30);
constexpr uint32_t kLanePhyStatus = (1u << 29) | (1u << 28);
constexpr uint32_t kPowerDownUpdate = (1u << 25) | (1u << 24);
constexpr uint32_t kPowerDownStateMask = (0xfu << 20) | (0xfu << 16);
constexpr uint32_t powerDownState(uint8_t state) { return (uint32_t{state} << 20) | (state << 16); }
constexpr uint32_t kPowerStateReadyMask = 0xfu << 4;
constexpr uint32_t kPowerStateActiveMask = 0xf;
constexpr uint32_t kStaggeringMask = 0xffu << 8;
constexpr uint8_t kStateActive = 0x0;   // XELPDP_P0_STATE_ACTIVE
constexpr uint8_t kStateReady = 0x2;    // XELPDP_P2_STATE_READY and _RESET
constexpr uint8_t kStateDisabled = 0x9; // XELPDP_P2PG_STATE_DISABLE, a C10's

// XELPDP_PORT_CLOCK_CTL: lane 0's PLL and reference clock requests and acknowledgements, lane 1's
// four bits lower, the DDI clock's source (MAXPCLK) and the forwarded clock.
constexpr uint32_t kPllRequest0 = 1u << 31;
constexpr uint32_t kPllAck0 = 1u << 30;
constexpr uint32_t kRefclkRequest0 = 1u << 29;
constexpr uint32_t kRefclkAck0 = 1u << 28;
constexpr uint32_t kPllRequests = kPllRequest0 | (kPllRequest0 >> 4);
constexpr uint32_t kPllAcks = kPllAck0 | (kPllAck0 >> 4);
constexpr uint32_t kRefclkRequests = kRefclkRequest0 | (kRefclkRequest0 >> 4);
constexpr uint32_t kRefclkAcks = kRefclkAck0 | (kRefclkAck0 >> 4);
constexpr uint32_t kClockSelectMask = 0x1fu << 12;
constexpr uint32_t kClockSelectMaxPclk = 0x8u << 12;
constexpr uint32_t kForwardClockUngate = 1u << 10;
constexpr uint32_t kLane1ClockSelect = 1u << 8;
constexpr uint32_t kSscEnable = (1u << 1) | (1u << 0);

// The C10's vendor registers.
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

constexpr unsigned kBothLanes = 0x3;

// mtl_c10_trans_dp14's entries: swing, pre-cursor and post-cursor.
struct Translation {
  uint8_t swing;
  uint8_t preCursor;
  uint8_t postCursor;
};
constexpr Translation kTranslations[] = {{26, 0, 0}, {33, 0, 6}, {38, 0, 11}, {43, 0, 19},
                                         {39, 0, 0}, {45, 0, 7}, {46, 0, 13}, {46, 0, 0},
                                         {55, 0, 7}, {62, 0, 0}};

uint32_t messageControl(unsigned lane) { return reg::kMessageControl + 4 * lane; }
uint32_t messageStatus(unsigned lane) { return reg::kMessageStatus + 4 * lane; }
} // namespace

void C10Phy::programTimers() {
  for (unsigned lane = 0; lane < 2; ++lane) {
    mmio_.modify(reg::kMessageTimer + 4 * lane, kTimerMask, kTimerValue);
  }
}

void C10Phy::resetBus(unsigned lane) {
  mmio_.write(messageControl(lane), kTransactionReset);
  (void)mmio_.spin(messageControl(lane), kTransactionReset, 0, kMessageTimeout);
  mmio_.modify(messageStatus(lane), 0, kResponseReady | kResponseError);
}

bool C10Phy::readOnce(unsigned lane, uint16_t address, uint8_t &value) {
  if (!mmio_.spin(messageControl(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(messageStatus(lane), 0, kResponseReady | kResponseError);
  mmio_.write(messageControl(lane), kPending | kCommandRead | address);
  uint32_t status = 0;
  if (!mmio_.spin(messageStatus(lane), kResponseReady, kResponseReady, kMessageTimeout, &status) ||
      (status & kResponseError) || ((status & kResponseTypeMask) != kReadAck)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(messageStatus(lane), 0, kResponseReady | kResponseError);
  value = static_cast<uint8_t>(status >> 16);
  return true;
}

bool C10Phy::writeOnce(unsigned lane, uint16_t address, uint8_t value, bool committed) {
  if (!mmio_.spin(messageControl(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(messageStatus(lane), 0, kResponseReady | kResponseError);
  mmio_.write(messageControl(lane),
              kPending | (committed ? kCommandWriteCommitted : kCommandWriteUncommitted) |
                  (uint32_t{value} << 16) | address);
  if (!mmio_.spin(messageControl(lane), kPending, 0, kMessageTimeout)) {
    resetBus(lane);
    return false;
  }
  if (committed) {
    uint32_t status = 0;
    if (!mmio_.spin(messageStatus(lane), kResponseReady, kResponseReady, kMessageTimeout,
                    &status) ||
        (status & kResponseError) || ((status & kResponseTypeMask) != kWriteAck)) {
      resetBus(lane);
      return false;
    }
  } else if (mmio_.read(messageStatus(lane)) & kResponseError) {
    resetBus(lane);
    return false;
  }
  mmio_.modify(messageStatus(lane), 0, kResponseReady | kResponseError);
  return true;
}

uint8_t C10Phy::read(unsigned lane, uint16_t address) {
  uint8_t value = 0;
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (readOnce(lane, address, value)) {
      return value;
    }
  }
  ++failures_;
  return 0;
}

void C10Phy::write(unsigned lane, uint16_t address, uint8_t value, bool committed) {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (writeOnce(lane, address, value, committed)) {
      return;
    }
  }
  ++failures_;
}

void C10Phy::modify(unsigned lanes, uint16_t address, uint8_t clear, uint8_t set, bool committed) {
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

bool C10Phy::powerDown(uint8_t state) {
  mmio_.modify(reg::kPortBuffer2, kPowerDownStateMask, powerDownState(state));
  for (unsigned lane = 0; lane < 2; ++lane) {
    if (!mmio_.spin(messageControl(lane), kPending, 0, kMessageTimeout)) {
      resetBus(lane);
    }
  }
  mmio_.modify(reg::kPortBuffer2, kPowerDownUpdate, kPowerDownUpdate);
  return mmio_.spin(reg::kPortBuffer2, kPowerDownUpdate, 0, 2ms);
}

bool C10Phy::enablePll(const C10Pll &pll, uint8_t lanes, std::string &failure) {
  programTimers();

  // intel_program_port_clock_ctl: no lane reversal, the DDI clock from the PLL's MAXPCLK, the
  // forwarded clock ungated, and no spread spectrum.
  mmio_.modify(reg::kPortBuffer1, kPortReversal, 0);
  mmio_.modify(reg::kPortClock,
               kLane1ClockSelect | kForwardClockUngate | kClockSelectMask | kSscEnable,
               kForwardClockUngate | kClockSelectMaxPclk);

  // intel_cx0_phy_lane_reset: out of SOC reset, both lanes' pipes reset, lane 0's reference clock
  // requested, both lanes reset into their ready state, the ready and active states set, and the
  // lanes let out of reset.
  if (!mmio_.spin(reg::kPortBuffer1, kSocPhyReady, kSocPhyReady, 10ms)) {
    failure = "the PHY did not leave SOC reset";
    return false;
  }
  mmio_.modify(reg::kPortBuffer2, kLanePipeReset, kLanePipeReset);
  if (!mmio_.spin(reg::kPortBuffer2, kLanePhyStatus, kLanePhyStatus, 10ms)) {
    failure = "the PHY's lanes did not enter reset";
    return false;
  }
  mmio_.modify(reg::kPortClock, kRefclkRequests, kRefclkRequest0);
  if (!mmio_.spin(reg::kPortClock, kRefclkAcks, kRefclkAck0, 10ms)) {
    failure = "the PHY's reference clock was not acknowledged";
    return false;
  }
  if (!powerDown(kStateReady)) {
    failure = "the PHY's lanes did not reset";
    return false;
  }
  mmio_.modify(reg::kPortBuffer2, kPowerStateReadyMask, uint32_t{kStateReady} << 4);
  mmio_.modify(reg::kPortBuffer3, kPowerStateActiveMask | kStaggeringMask, kStateActive);
  mmio_.modify(reg::kPortBuffer2, kLanePipeReset, 0);
  if (!mmio_.spin(reg::kPortBuffer2, kLanePhyStatus, 0, 2ms)) {
    failure = "the PHY's lanes did not leave reset";
    return false;
  }
  if (!powerDown(kStateReady)) {
    failure = "the PHY's lanes did not become ready";
    return false;
  }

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
  auto disables = static_cast<uint8_t>((0xfu << lanes) & 0xf);
  for (unsigned index = 0; index < 4; ++index) {
    auto tx = index % 2 + 1;
    auto lane = index / 2;
    modify(1u << lane, txControl(tx, 2), kDisableSingleTx,
           (disables & (1u << index)) ? kDisableSingleTx : 0, true);
  }
  modify(kBothLanes, kVdrControl1, 0, kUpdateConfiguration, true);

  // The DDI's link symbol clock, then lane 0's PLL requested and locked.
  mmio_.write(reg::kDdiClockFrequency, pll.rateKhz);
  mmio_.modify(reg::kPortClock, kPllRequests, kPllRequest0);
  if (!mmio_.spin(reg::kPortClock, kPllAcks, kPllAck0, 1ms)) {
    failure = "the PHY's PLL did not lock";
    return false;
  }
  return true;
}

void C10Phy::disablePll() {
  programTimers();
  (void)powerDown(kStateDisabled);
  mmio_.modify(reg::kPortClock, kPllRequests | kRefclkRequests, 0);
  mmio_.write(reg::kDdiClockFrequency, 0);
  (void)mmio_.spin(reg::kPortClock, kPllAcks | kRefclkAcks, 0, 1ms);
  mmio_.modify(reg::kPortClock, kClockSelectMask, 0);
  mmio_.modify(reg::kPortClock, kForwardClockUngate, 0);
}

bool C10Phy::pllEnabled() const { return mmio_.read(reg::kPortClock) & kPllRequest0; }

void C10Phy::setSignalLevels(const std::array<uint8_t, 4> &drive, uint8_t lanes) {
  programTimers();
  modify(kBothLanes, kVdrControl1, 0, kMessageBusAccess, true);
  modify(kBothLanes, kCmn3, kVboostMask, kEdpVboost, false);
  modify(kBothLanes, kTx1, kTermControlMask, kEdpTermControl, true);
  for (unsigned index = 0; index < lanes; ++index) {
    const auto &entry = kTranslations[c10Level(drive[index])];
    auto lane = index / 2;
    auto tx = index % 2;
    modify(1u << lane, override(lane, tx, 0), kLevelMask, entry.preCursor, true);
    modify(1u << lane, override(lane, tx, 1), kLevelMask, entry.swing, true);
    modify(1u << lane, override(lane, tx, 2), kLevelMask, entry.postCursor, true);
  }
  modify(kBothLanes, kOverride, 0, kOverrideTx1 | kOverrideTx2, true);
  modify(kBothLanes, kVdrControl1, 0, kUpdateConfiguration, true);
}
} // namespace desktop::intel_gpu
