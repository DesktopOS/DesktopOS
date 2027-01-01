/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The PHY of a Mac's USB-C or HDMI port
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's drivers/phy/apple/atc.c, under its BSD-2-Clause license.
 * Copyright (C) The Asahi Linux Contributors
 * Author: Sven Peter <sven@kernel.org>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#include "phy.h"

#include <utility>

// The registers and the order they are written in are known from watching Apple's own driver, as
// Asahi Linux did, and most of their names from what it logs. Some of what has to be written has no
// known meaning.
namespace desktop::apple_phy {
namespace {
constexpr uint32_t kSettling = 10;

// The core window.
constexpr uint32_t kPowerOverrides = 0x08;
constexpr uint32_t kCommonBig = 1u << 1;
constexpr uint32_t kCommonSmall = 1u << 3;
constexpr uint32_t kCommonClamp = 1u << 5;
constexpr uint32_t kReceiveSmall = 3u << 8;
constexpr uint32_t kReceiveBig = 3u << 12;
constexpr uint32_t kReceiveClamp = 3u << 16;

constexpr uint32_t kSleep = 0x1b0;
constexpr uint32_t kSendBig = 3u << 2;
constexpr uint32_t kSendSmall = 3u << 6;
constexpr uint32_t kSendClamp = 3u << 10;

// Three bits for each of lane 0's receiver and transmitter, and then lane 1's.
constexpr uint32_t kLaneModes = 0x48;
constexpr uint32_t kLaneModeBits = 6;
constexpr uint32_t kLaneModeMask = 0x3f;
constexpr uint32_t kLaneUsb3 = 1 | (1 << 3);
constexpr uint32_t kLaneDisplay = 2 | (2 << 3);
constexpr uint32_t kLaneOff = 3 | (3 << 3);

constexpr uint32_t kCrossbar = 0x4c;
constexpr uint32_t kCrossbarProtocol = 0x1f;
constexpr uint32_t kProtocolUsb3 = 0x0a;
constexpr uint32_t kProtocolUsb3Display = 0x10;
constexpr uint32_t kProtocolFlipped = 1;
constexpr uint32_t kProtocolDisplay = 0x14;
constexpr uint32_t kCrossbarDisplay = 0xfff << 5;
constexpr uint32_t kCrossbarDisplayOne = 0x008 << 5;
constexpr uint32_t kCrossbarDisplayAll = 0x100 << 5;
constexpr uint32_t kCrossbarDisplayBoth = 1u << 17;

// The PHY's self-test, which puts lane 0 in a state the controller's host mode needs.
constexpr uint32_t kTestRun = 0x84;
constexpr uint32_t kTestClock = 1u << 27;
constexpr uint32_t kTestEnable = 1u << 28;
constexpr uint32_t kTestOverrides = 0x8c;
constexpr uint32_t kTestOverrideReset = 1u << 13;
constexpr uint32_t kTestOverridePower = 1u << 25;
constexpr uint32_t kTestRead = 0x90;
constexpr uint32_t kTestReadStatus = 1u << 2;
constexpr uint32_t kTestStatus = 0x9c;
constexpr uint32_t kTestStatusReady = 1u << 0;
constexpr uint32_t kTestStatusBusy = 1u << 23;
constexpr uint32_t kTestReset = 0xa8;
constexpr uint32_t kTestResetOff = 1u << 0;
constexpr uint32_t kTestPower = 0xac;
constexpr uint32_t kTestPowerMask = 0xf << 10;
constexpr uint32_t kTestPowerDown = 3u << 10;
constexpr uint32_t kTestPatience = 10000;

constexpr uint32_t kPllState = 0x1014;
constexpr uint32_t kPllStateOverrides = 0x1fe000;
constexpr uint32_t kPllCommand = 0x2000;
constexpr uint32_t kPllCommandOverride = 1u << 28;
constexpr uint32_t kUsbPllClocks = 0x2a00;
constexpr uint32_t kUsbPllPipeClock = 1u << 1;
constexpr uint32_t kUsbPllReference = 1u << 5;

constexpr uint32_t kPllControl = 0x1028;
constexpr uint32_t kPllAwaitsCommon = 1u << 24;
constexpr uint32_t kPllCommandSend = 1u << 0;
constexpr uint32_t kPllCommandTaken = 1u << 1;
constexpr uint32_t kPllCommandShift = 3;
constexpr uint32_t kPllCommandMask = 0x1ffffff << kPllCommandShift;
constexpr uint32_t kPllPatience = 10000;

// The PLL of the display's clocks, in the order its parts are set up.
constexpr uint32_t kDisplayPllCount = 0x2080;
constexpr uint32_t kDisplayPllFraction = 0x2084;
constexpr uint32_t kDisplayPllDividers = 0x2088;
constexpr uint32_t kDisplayPllOutputs = 0x2200;
constexpr uint32_t kDisplayPllOutputsOn = (1u << 2) | (1u << 4) | (1u << 6);
constexpr uint32_t kDisplayPllReferenceDivider = 0x2208;
constexpr uint32_t kDisplayPllBias = 0x2214;
constexpr uint32_t kDisplayPllBiasReady = 1u << 0;
constexpr uint32_t kDisplayPllRegulator = 0x2220;
constexpr uint32_t kDisplayPllRegulatorOff = 1u << 7;
constexpr uint32_t kDisplayPllReference = 0x2224;

constexpr uint32_t kSendCalibration = 0x0a20;
constexpr uint32_t kCommonStatus = 0x0a74;
constexpr uint32_t kCommonReady = 1u << 0;

constexpr uint32_t kDisplayControl = 0x7000;
constexpr uint32_t kDisplayClockReset = 1u << 0;
constexpr uint32_t kDisplayClockDivided = 1u << 1;
constexpr uint32_t kDisplayLaneReset = 1u << 2;
constexpr uint32_t kDisplayLaneResetOverride = 1u << 3;
constexpr uint32_t kDisplayClocks = 7u << 13;
constexpr uint32_t kDisplayClockStatus = 0x7044;
constexpr uint32_t kDisplayClockLocked = 1u << 3;

// Each lane's receiver, where a DisplayPort lane is taken from the USB controller's hands.
constexpr uint32_t kLaneState[2] = {0x9010, 0x10010};
constexpr uint32_t kLaneStateOverride = 1u << 0;
constexpr uint32_t kLaneStateRequest = 1u << 9;

// And the rest of a lane, whose receiver has to do with sending too.
constexpr uint32_t kLaneReceiver[2] = {0x9000, 0x10000};
constexpr uint32_t kLaneReceiverShared[2] = {0xb000, 0x12000};
constexpr uint32_t kLaneSenderShared[2] = {0xd000, 0x14000};
constexpr uint32_t kLaneSends = 0xf0;
constexpr uint32_t kLaneSendsBit = 1u << 0;

constexpr uint32_t kPower = 0x20000;
constexpr uint32_t kPowerStatus = 0x20004;
constexpr uint32_t kPowerSmall = 1u << 0;
constexpr uint32_t kPowerBig = 1u << 1;
constexpr uint32_t kPowerClamp = 1u << 2;
constexpr uint32_t kPowerBusResetOff = 1u << 3;
constexpr uint32_t kPowerResetOff = 1u << 4;
constexpr uint32_t kPowerOffPatience = 1000;
constexpr uint32_t kPowerOnPatience = 100000;

constexpr uint32_t kMisc = 0x20008;
constexpr uint32_t kMiscResetOff = 1u << 0;
constexpr uint32_t kMiscSwap = 1u << 2;

// The DisplayPort window: the side channel, which is off unless the lanes are a display's.
constexpr uint32_t kAuxConfiguration = 0x0000;
constexpr uint32_t kAuxConfigurationOff = 1u << 4;
constexpr uint32_t kAuxRegulator = 0x0008;
constexpr uint32_t kAuxMargin = 0x000c;
constexpr uint32_t kAuxShared = 0x0204;
constexpr uint32_t kAuxSharedAdjust = 0x0208;
constexpr uint32_t kAux = 0x4000;
constexpr uint32_t kAuxSmall = 1u << 0;
constexpr uint32_t kAuxBig = 1u << 1;
constexpr uint32_t kAuxClamp = 1u << 2;
constexpr uint32_t kAuxOff = 1u << 4;

// The USB 2 window.
constexpr uint32_t kUsb2Mode = 0x00;
constexpr uint32_t kUsb2Run = 2;
constexpr uint32_t kUsb2Isolated = 4;
constexpr uint32_t kUsb2Control = 0x04;
constexpr uint32_t kUsb2Reset = 1u << 0;
constexpr uint32_t kUsb2PortReset = 1u << 1;
constexpr uint32_t kUsb2BusResetOff = 1u << 2;
constexpr uint32_t kUsb2LowPower = 1u << 3;
constexpr uint32_t kUsb2Signals = 0x08;
constexpr uint32_t kUsb2HasPower = 0xf;
constexpr uint32_t kUsb2Host = 7u << 12;
constexpr uint32_t kUsb2Clocks = 0x1c;
constexpr uint32_t kUsb2ClocksOff = 3u << 29;

// The pipe window: what the controller's fast side is connected to, either the PHY or a stand-in
// that never has anything connected. Its lock keeps the controller still meanwhile.
constexpr uint32_t kPipeOverride = 0x00;
constexpr uint32_t kPipeOverrideValid = 1u << 0;
constexpr uint32_t kPipeOverrideDetect = 1u << 2;
constexpr uint32_t kPipeOverrideValues = 0x04;
constexpr uint32_t kPipeDetected = 3u << 1;
constexpr uint32_t kPipeSelect = 0x0c;
constexpr uint32_t kPipeClock = 7u << 3;
constexpr uint32_t kPipeClockOff = 0u << 3;
constexpr uint32_t kPipeClockUsb3 = 1u << 3;
constexpr uint32_t kPipeClockStandIn = 4u << 3;
constexpr uint32_t kPipeData = 7u << 0;
constexpr uint32_t kPipeDataUsb3 = 0;
constexpr uint32_t kPipeDataStandIn = 2;
constexpr uint32_t kPipeLock = 0x10;
constexpr uint32_t kPipeLocked = 0x14;
constexpr uint32_t kPipeLockBit = 1u << 0;
constexpr uint32_t kPipeLockPatience = 1000;
constexpr uint32_t kControllerReset = 0x1c;
constexpr uint32_t kControllerResetOff = 1u << 0;
constexpr uint32_t kControllerClamp = 1u << 4;
constexpr uint32_t kPipeUnselected = 0x20;
constexpr uint32_t kPipeUnselectedPower = 0xf;
constexpr uint32_t kPipeUnselectedReset = 1u << 12;

constexpr uint32_t bits(unsigned high, unsigned low) {
  return static_cast<uint32_t>(((uint64_t{1} << (high - low + 1)) - 1) << low);
}

// How the PLL and the lanes are set up for a rate.
struct RateSetup {
  uint32_t count;
  uint32_t fractionOf;
  uint32_t fraction;
  uint32_t clockDivider;
  uint32_t lowClock;
  uint32_t outputDivider;

  // Whether the clocks' own regulators are left out, and whether the lanes' clock is halved.
  bool bypass;
  bool halved;
};
constexpr RateSetup kRates[] = {
    {0x21c, 0x0000, 0x0000, 0x13, 5, 2, true, true},
    {0x1c2, 0x3ffe, 0x1fff, 0x09, 5, 2, true, false},
    {0x1c2, 0x3ffe, 0x1fff, 0x04, 5, 0, true, false},
    {0x2a3, 0x3ffc, 0x2ffd, 0x04, 6, 0, false, false},
};
} // namespace

bool Registers::await(Window window, uint32_t at, uint32_t mask, uint32_t value,
                      uint32_t microseconds) {
  for (uint32_t waited = 0; waited <= microseconds; waited += kSettling) {
    if ((read(window, at) & mask) == value) {
      return true;
    }
    pause(kSettling);
  }
  return false;
}

std::optional<Tunings> parseTunings(std::span<const uint8_t> bytes, uint64_t size) {
  constexpr size_t kNumber = sizeof(uint32_t);
  constexpr size_t kEntry = 3 * kNumber;
  if (bytes.size() % kEntry) {
    return std::nullopt;
  }
  auto number = [&](size_t at) {
    return (uint32_t{bytes[at]} << 24) | (uint32_t{bytes[at + 1]} << 16) |
           (uint32_t{bytes[at + 2]} << 8) | bytes[at + 3];
  };
  Tunings found;
  for (size_t at = 0; at < bytes.size(); at += kEntry) {
    Tuning each{number(at), number(at + kNumber), number(at + 2 * kNumber)};
    if ((each.at % kNumber) || (size < kNumber) || (each.at > size - kNumber)) {
      return std::nullopt;
    }
    found.push_back(each);
  }
  return found;
}

void Phy::tune(Window window, const Tunings &tunings) {
  for (const auto &each : tunings) {
    auto old = registers_.read(window, each.at);
    auto value = (old & ~each.mask) | each.value;
    if (value != old) {
      registers_.write(window, each.at, value);
    }
  }
}

void Phy::rest() {
  registers_.clear(Window::kPipe, kControllerReset, kControllerResetOff);
  registers_.set(Window::kPipe, kControllerReset, kControllerClamp);
  usb2Off();
  (void)powerOff();
  selectPipe(kPipeDataStandIn, kPipeClockStandIn);
  lanes_ = Lanes::kNone;
  rate_.reset();
}

void Phy::usb2Off() {
  registers_.write(Window::kUsb2, kUsb2Mode, kUsb2Isolated);
  registers_.pause(kSettling);
  registers_.set(Window::kUsb2, kUsb2Control, kUsb2LowPower);
  registers_.pause(kSettling);
  registers_.set(Window::kUsb2, kUsb2Control, kUsb2PortReset);
  registers_.pause(kSettling);
  registers_.set(Window::kUsb2, kUsb2Control, kUsb2Reset);
  registers_.pause(kSettling);
  registers_.clear(Window::kUsb2, kUsb2Control, kUsb2BusResetOff);
  registers_.pause(kSettling);
  registers_.set(Window::kUsb2, kUsb2Clocks, kUsb2ClocksOff);
}

void Phy::usb2On() {
  registers_.set(Window::kUsb2, kUsb2Signals, kUsb2HasPower);
  registers_.pause(kSettling);
  registers_.clear(Window::kUsb2, kUsb2Control, kUsb2LowPower);
  registers_.pause(kSettling);
  registers_.clear(Window::kUsb2, kUsb2Control, kUsb2Reset);
  registers_.pause(kSettling);
  registers_.clear(Window::kUsb2, kUsb2Control, kUsb2PortReset);
  registers_.pause(kSettling);
  registers_.set(Window::kUsb2, kUsb2Control, kUsb2BusResetOff);
  registers_.pause(kSettling);
  registers_.clear(Window::kUsb2, kUsb2Clocks, kUsb2ClocksOff);
  registers_.write(Window::kUsb2, kUsb2Mode, kUsb2Run);
}

bool Phy::powerOff() {
  registers_.set(Window::kDisplayPort, kAux, kAuxOff);
  registers_.set(Window::kDisplayPort, kAuxConfiguration, kAuxConfigurationOff);
  registers_.set(Window::kDisplayPort, kAux, kAuxClamp);
  registers_.clear(Window::kDisplayPort, kAux, kAuxSmall);
  registers_.pause(kSettling);
  registers_.clear(Window::kDisplayPort, kAux, kAuxBig);
  registers_.pause(kSettling);
  registers_.clear(Window::kCore, kDisplayControl, kDisplayLaneReset);
  registers_.clear(Window::kCore, kDisplayControl, kDisplayClocks);

  registers_.clear(Window::kCore, kPower, kPowerResetOff);
  registers_.set(Window::kCore, kPower, kPowerClamp);
  registers_.clear(Window::kCore, kMisc, kMiscResetOff | kMiscSwap);
  registers_.clear(Window::kCore, kPower, kPowerBusResetOff);
  registers_.clear(Window::kCore, kPower, kPowerBig);
  if (!registers_.await(Window::kCore, kPowerStatus, kPowerBig, 0, kPowerOffPatience)) {
    return false;
  }
  registers_.clear(Window::kCore, kPower, kPowerSmall);
  return registers_.await(Window::kCore, kPowerStatus, kPowerSmall, 0, kPowerOffPatience);
}

bool Phy::powerOn() {
  usb2On();
  registers_.set(Window::kCore, kMisc, kMiscResetOff);
  for (auto part : {kPowerSmall, kPowerBig}) {
    registers_.set(Window::kCore, kPower, part);
    if (!registers_.await(Window::kCore, kPowerStatus, part, part, kPowerOnPatience)) {
      return false;
    }
  }
  registers_.clear(Window::kCore, kPower, kPowerClamp);
  registers_.set(Window::kCore, kPower, kPowerBusResetOff);
  return true;
}

bool Phy::start(Lanes lanes, bool flipped) {
  if (!powerOn()) {
    return false;
  }

  tune(Window::kCore, calibration_.common[0]);
  tune(Window::kFabric, calibration_.fabric);
  tune(Window::kCore, calibration_.common[1]);
  if (lanes == Lanes::kUsb3) {
    tune(Window::kCore, calibration_.usbLane[flipped ? 1 : 0]);
    tune(Window::kCore, calibration_.displayLane[flipped ? 0 : 1]);
  } else if (lanes == Lanes::kDisplay) {
    tune(Window::kCore, calibration_.displayLane[flipped ? 1 : 0]);
    tune(Window::kCore, calibration_.displayLane[flipped ? 0 : 1]);
  }

  registers_.set(Window::kCore, kPllState, kPllStateOverrides);
  registers_.set(Window::kCore, kPllCommand, kPllCommandOverride);
  for (auto [at, bits] : {std::pair{kPowerOverrides, kCommonSmall},
                          {kPowerOverrides, kCommonBig},
                          {kPowerOverrides, kCommonClamp},
                          {kSleep, kSendSmall},
                          {kSleep, kSendBig},
                          {kSleep, kSendClamp},
                          {kPowerOverrides, kReceiveBig},
                          {kPowerOverrides, kReceiveSmall},
                          {kPowerOverrides, kReceiveClamp}}) {
    registers_.set(Window::kCore, at, bits);
    registers_.pause(kSettling);
  }

  if (lanes == Lanes::kDisplay) {
    sideChannelOn();
  }
  registers_.set(Window::kCore, kUsbPllClocks, kUsbPllPipeClock);
  registers_.set(Window::kCore, kUsbPllClocks, kUsbPllReference);
  configureLanes(lanes, flipped);
  registers_.set(Window::kCore, kPower, kPowerResetOff);
  lanes_ = lanes;
  rate_.reset();
  return true;
}

// The lanes USB 3 does not use are set up for DisplayPort even with none there: as USB 3's, they
// keep it from working.
void Phy::configureLanes(Lanes lanes, bool flipped) {
  auto usb3 = lanes == Lanes::kUsb3;
  auto display = lanes == Lanes::kDisplay;
  auto displays = [&](unsigned lane) { return display || (usb3 && ((lane == 1) != flipped)); };
  for (unsigned lane = 0; lane < 2; ++lane) {
    auto mode = displays(lane) ? kLaneDisplay : usb3 ? kLaneUsb3 : kLaneOff;
    registers_.change(Window::kCore, kLaneModes, kLaneModeMask << (lane * kLaneModeBits),
                      mode << (lane * kLaneModeBits));
  }
  auto protocol =
      display ? kProtocolDisplay
              : ((usb3 ? kProtocolUsb3Display : kProtocolUsb3) | (flipped ? kProtocolFlipped : 0));
  registers_.change(Window::kCore, kCrossbar, kCrossbarProtocol, protocol);
  registers_.change(Window::kCore, kMisc, kMiscSwap, (usb3 && flipped) ? kMiscSwap : 0);
  auto both = display && !flipped;
  registers_.change(Window::kCore, kCrossbar, kCrossbarDisplay,
                    both              ? kCrossbarDisplayAll
                    : usb3 || display ? kCrossbarDisplayOne
                                      : 0);
  registers_.change(Window::kCore, kCrossbar, kCrossbarDisplayBoth,
                    both ? kCrossbarDisplayBoth : 0);
  for (unsigned lane = 0; lane < 2; ++lane) {
    setLane(lane, displays(lane));
  }
}

void Phy::setLane(unsigned lane, bool display) {
  registers_.change(Window::kCore, kLaneState[lane], kLaneStateOverride,
                    display ? kLaneStateOverride : 0);
  registers_.pause(kSettling);
  if (display) {
    registers_.clear(Window::kCore, kLaneState[lane], kLaneStateRequest);
  }
}

// Powers the side channel a display and what drives it talk over, and gives the lanes a display's
// clocks.
void Phy::sideChannelOn() {
  registers_.set(Window::kCore, kDisplayControl, kDisplayLaneReset);
  registers_.set(Window::kCore, kDisplayControl, kDisplayLaneResetOverride);
  for (auto [select, on] : {std::pair{10u, 1u << 15}, {4u, 1u << 13}, {7u, 1u << 14}}) {
    registers_.change(Window::kCore, kDisplayControl, 7u << select, 1u << select);
    registers_.set(Window::kCore, kDisplayControl, on);
  }
  registers_.set(Window::kCore, kPllControl, kPllAwaitsCommon);

  constexpr auto kDisplay = Window::kDisplayPort;
  registers_.set(kDisplay, kAux, kAuxClamp);
  registers_.set(kDisplay, kAux, kAuxSmall);
  registers_.pause(kSettling);
  registers_.set(kDisplay, kAux, kAuxBig);
  registers_.pause(kSettling);
  registers_.clear(kDisplay, kAux, kAuxClamp);
  registers_.clear(kDisplay, kAux, kAuxOff);
  // How its ends are matched, and what it takes as a signal.
  registers_.clear(kDisplay, kAux, 1u << 10);
  registers_.change(kDisplay, kAux, bits(9, 5), 0x16 << 5);
  registers_.set(kDisplay, kAuxRegulator, 0x1c00);
  registers_.change(kDisplay, kAuxSharedAdjust, bits(22, 20), 5 << 20);
  registers_.set(kDisplay, kAuxSharedAdjust, 1u << 19);
  registers_.clear(kDisplay, kAuxMargin, 1u << 5);
  registers_.clear(kDisplay, kAuxConfiguration, kAuxConfigurationOff);
  registers_.set(kDisplay, kAuxShared, 1u << 15);
  registers_.change(kDisplay, kAuxConfiguration, bits(25, 22), 3 << 22);
  registers_.change(kDisplay, kAuxMargin, bits(10, 6), 12 << 6);
}

// A command that is not taken is no reason to give up, as what it does is looked for afterward.
bool Phy::commandPll(uint32_t command) {
  registers_.change(Window::kCore, kPllCommand,
                    kPllCommandMask | kPllCommandSend | kPllCommandOverride,
                    (command << kPllCommandShift) | kPllCommandSend | kPllCommandOverride);
  auto taken = registers_.await(Window::kCore, kPllCommand, kPllCommandTaken, kPllCommandTaken,
                                kPllPatience);
  registers_.clear(Window::kCore, kPllCommand, kPllCommandSend);
  return taken;
}

bool Phy::setRate(DisplayRate rate) {
  if (lanes_ != Lanes::kDisplay) {
    return false;
  }
  if (rate_ == rate) {
    return true;
  }
  rate_.reset();
  if (!registers_.await(Window::kCore, kCommonStatus, kCommonReady, kCommonReady, kPllPatience)) {
    return false;
  }

  const auto &setup = kRates[static_cast<size_t>(rate)];
  auto change = [this](uint32_t at, uint32_t mask, uint32_t value) {
    registers_.change(Window::kCore, at, mask, value);
  };
  change(kDisplayPllReference, bits(1, 0), 0);
  change(kDisplayPllCount, bits(9, 0), setup.count);
  change(kDisplayPllCount, bits(13, 10), 0);
  change(kDisplayPllCount, bits(17, 14), 8 << 14);
  change(kDisplayPllCount, bits(21, 18), 3 << 18);
  change(kDisplayPllCount, bits(25, 22), 8 << 22);
  change(kDisplayPllCount, bits(29, 26), 7 << 26);
  change(kDisplayPllCount, bits(31, 30), 0);
  change(kDisplayPllFraction, bits(13, 0), setup.fractionOf);
  change(kDisplayPllFraction, bits(27, 14), setup.fraction << 14);
  change(kDisplayPllDividers, bits(8, 0), 0);
  change(kDisplayPllDividers, bits(13, 9), setup.clockDivider << 9);
  change(kDisplayPllDividers, bits(15, 14), 1 << 14);
  change(kDisplayPllDividers, bits(19, 16), setup.lowClock << 16);
  change(kDisplayPllDividers, bits(21, 20), setup.outputDivider << 20);
  change(kDisplayPllDividers, 1u << 22, 1u << 22);
  change(kDisplayPllReferenceDivider, bits(20, 16), 7 << 16);
  change(kDisplayPllRegulator, kDisplayPllRegulatorOff, setup.bypass ? kDisplayPllRegulatorOff : 0);
  registers_.set(Window::kCore, kDisplayPllBias, kDisplayPllBiasReady);
  registers_.set(Window::kCore, kDisplayPllOutputs, kDisplayPllOutputsOn);

  constexpr uint32_t kCommandStart = 0;
  constexpr uint32_t kCommandRun = 0x2800;
  (void)commandPll(kCommandStart);
  if (!registers_.await(Window::kCore, kDisplayClockStatus, kDisplayClockLocked,
                        kDisplayClockLocked, kPllPatience)) {
    return false;
  }
  (void)commandPll(kCommandRun);

  driveLane(0, rate);
  driveLane(1, rate);
  registers_.clear(Window::kCore, kDisplayControl, kDisplayClockReset);
  registers_.clear(Window::kCore, kDisplayControl, kDisplayClockDivided);
  rate_ = rate;
  return true;
}

// Has a lane send. Most of what is set has a bit beside it that has the PHY take it from here
// rather than from what it is connected to.
void Phy::driveLane(unsigned lane, DisplayRate rate) {
  const auto &setup = kRates[static_cast<size_t>(rate)];
  auto force = [this](uint32_t at, uint32_t mask, uint32_t value, uint32_t override) {
    registers_.change(Window::kCore, at, mask, value);
    registers_.set(Window::kCore, at, override);
  };
  auto settle = [this] { registers_.pause(kSettling); };
  auto on = [](bool is, uint32_t bit) { return is ? bit : 0; };
  auto calibration = (registers_.read(Window::kCore, kSendCalibration) >> 20) & 0xf;

  auto sender = kLaneSenderShared[lane];
  auto receiver = kLaneReceiverShared[lane];
  auto senderClock = sender + 0x24;
  force(senderClock, 1u << 13, 1u << 13, 1u << 12);
  settle();
  force(senderClock, 1u << 15, 1u << 15, 1u << 14);
  settle();
  for (auto [bit, override] : {std::pair{1u << 9, 1u << 8}, {1u << 11, 1u << 10}}) {
    registers_.change(Window::kCore, senderClock, bit, on(setup.bypass, bit));
    registers_.change(Window::kCore, senderClock, override, on(setup.bypass, override));
    settle();
  }

  registers_.set(Window::kCore, sender, 1u << 6);
  force(sender, 1u << 3, 1u << 3, 1u << 2);
  force(sender, 1u << 5, 0, 1u << 4);
  force(sender + 0x04, 1u << 9, on(setup.halved, 1u << 9), 1u << 8);
  force(sender + 0x04, 1u << 23, 1u << 23, 1u << 22);
  force(sender + 0x04, 1u << 11, 0, 1u << 10);
  force(sender + 0x08, bits(23, 20), 0xf << 20, 1u << 19);
  force(sender + 0x08, bits(18, 1), ((1u << calibration) - 1) << 1, 1u << 0);

  // How strongly each part of it sends, which starts at nothing.
  force(sender + 0x10, bits(18, 1), 0, 1u << 0);
  force(sender + 0x10, 1u << 20, 0, 1u << 19);
  force(sender + 0x14, bits(10, 1), 0, 1u << 0);
  force(sender + 0x14, 1u << 12, 0, 1u << 11);
  force(sender + 0x14, 1u << 14, 0, 1u << 13);
  force(sender + 0x14, bits(21, 16), 0, 1u << 15);
  force(sender + 0x14, 1u << 23, 0, 1u << 22);
  force(sender + 0x14, 1u << 25, 0, 1u << 24);
  force(sender + 0x08, 1u << 30, 0, 1u << 29);

  force(receiver + 0x04, 1u << 30, 0, 1u << 29);
  settle();
  registers_.set(Window::kCore, receiver + 0x04, 1u << 30);
  force(receiver + 0x30, 1u << 24, 1u << 24, 1u << 25);
  force(receiver + 0x48, bits(29, 25), calibration << 25, 1u << 30);
  registers_.change(Window::kCore, receiver + 0x54, bits(27, 25), 3 << 25);
  registers_.clear(Window::kCore, receiver + 0x28, bits(31, 27));
  registers_.set(Window::kCore, receiver + 0x34, 1u << 15);
  force(receiver + 0x48, 1u << 21, 0, 1u << 22);
  force(receiver + 0x54, 1u << 21, 0, 1u << 22);

  force(receiver + 0x60, 1u << 30, 1u << 30, 1u << 31);
  registers_.change(Window::kCore, receiver + 0x60, bits(29, 28), 3 << 28);
  force(receiver + 0x60, bits(14, 13), 2 << 13, 1u << 15);
  force(receiver + 0x60, bits(11, 7), 0x18 << 7, 1u << 12);
  force(receiver + 0x60, 1u << 18, 1u << 18, 1u << 19);
  force(receiver + 0x60, 1u << 16, 1u << 16, 1u << 17);
  settle();
  force(receiver + 0x60, 1u << 16, 0, 1u << 17);
  settle();

  force(receiver + 0x34, 1u << 0, 0, 1u << 1);
  force(receiver + 0x34, 1u << 2, 0, 1u << 3);
  force(receiver + 0x30, 1u << 30, 0, 1u << 31);
  force(receiver + 0x48, 1u << 23, 0, 1u << 24);
  registers_.set(Window::kCore, kLaneReceiver[lane] + kLaneSends, kLaneSendsBit);
  force(receiver + 0x54, 1u << 28, on(setup.halved, 1u << 28), 1u << 29);
  force(receiver + 0x54, 1u << 30, 0, 1u << 31);
  force(receiver + 0x30, 1u << 28, 0, 1u << 29);

  force(receiver + 0x4c, bits(19, 15), 0, 1u << 20);
  force(receiver + 0x4c, 1u << 21, 0, 1u << 22);
  force(receiver + 0x4c, bits(26, 23), 0, 1u << 27);
  force(receiver + 0x4c, bits(29, 28), 0, 1u << 30);
  force(receiver + 0x50, bits(3, 0), 0, 1u << 4);
  force(receiver + 0x50, bits(6, 5), 0, 1u << 7);
  force(receiver + 0x50, bits(10, 8), 0, 1u << 11);
  force(receiver + 0x50, bits(13, 12), 0, 1u << 14);
  force(receiver + 0x50, bits(16, 15), 0, 1u << 17);
  force(receiver + 0x50, bits(21, 18), 0, 1u << 22);

  force(receiver + 0x2c, 1u << 25, 1u << 25, 1u << 26);
  settle();
  force(receiver + 0x2c, 1u << 23, 1u << 23, 1u << 24);
  settle();
  registers_.change(Window::kCore, receiver + 0x28, bits(31, 27), 0xau << 27);
  registers_.set(Window::kCore, receiver + 0x34, 1u << 15);
  settle();
  force(receiver + 0x54, 1u << 23, 1u << 23, 1u << 24);
  settle();
  force(receiver, 1u << 20, 1u << 20, 1u << 21);
  force(receiver + 0x30, 1u << 22, 0, 1u << 23);
}

void Phy::host() { registers_.set(Window::kUsb2, kUsb2Signals, kUsb2Host); }

void Phy::release() {
  registers_.clear(Window::kPipe, kControllerReset, kControllerClamp);
  registers_.set(Window::kPipe, kControllerReset, kControllerResetOff);
}

void Phy::selectPipe(uint32_t data, uint32_t clock) {
  registers_.change(Window::kPipe, kPipeSelect, kPipeClock, kPipeClockOff);
  registers_.pause(kSettling);
  registers_.change(Window::kPipe, kPipeSelect, kPipeData, data);
  registers_.pause(kSettling);
  registers_.change(Window::kPipe, kPipeSelect, kPipeClock, clock);
  registers_.pause(kSettling);
}

bool Phy::lockPipe() {
  registers_.set(Window::kPipe, kPipeLock, kPipeLockBit);
  if (registers_.await(Window::kPipe, kPipeLocked, kPipeLockBit, kPipeLockBit, kPipeLockPatience)) {
    return true;
  }
  registers_.clear(Window::kPipe, kPipeLock, kPipeLockBit);
  return false;
}

void Phy::unlockPipe() {
  registers_.clear(Window::kPipe, kPipeLock, kPipeLockBit);
  (void)registers_.await(Window::kPipe, kPipeLocked, kPipeLockBit, 0, kPipeLockPatience);
}

// Tells the controller that nothing is connected, whatever the lanes say.
void Phy::holdDetection() {
  registers_.clear(Window::kPipe, kPipeOverrideValues, kPipeDetected);
  registers_.set(Window::kPipe, kPipeOverride, kPipeOverrideValid);
  registers_.set(Window::kPipe, kPipeOverride, kPipeOverrideDetect);
}

bool Phy::connect() {
  if (registers_.read(Window::kPipe, kPipeLocked) & kPipeLockBit) {
    unlockPipe();
  }
  if (lanes_ != Lanes::kUsb3) {
    return disconnect();
  }

  holdDetection();
  if (!lockPipe()) {
    return false;
  }
  registers_.set(Window::kCore, kTestReset, kTestResetOff);
  registers_.set(Window::kCore, kTestOverrides, kTestOverrideReset);
  tested_ = registers_.await(Window::kCore, kTestStatus, kTestStatusBusy, 0, kTestPatience);
  registers_.set(Window::kCore, kTestRead, kTestReadStatus);
  registers_.clear(Window::kCore, kTestRead, kTestReadStatus);
  registers_.change(Window::kCore, kTestPower, kTestPowerMask, kTestPowerDown);
  registers_.set(Window::kCore, kTestOverrides, kTestOverridePower);
  registers_.set(Window::kCore, kTestRun, kTestClock);
  registers_.set(Window::kCore, kTestRun, kTestEnable);
  registers_.write(Window::kCore, kTestRun, 0);
  tested_ = registers_.await(Window::kCore, kTestStatus, kTestStatusReady, kTestStatusReady,
                             kTestPatience) &&
            registers_.await(Window::kCore, kTestStatus, kTestStatusBusy, 0, kTestPatience) &&
            tested_;

  registers_.change(Window::kPipe, kPipeUnselected, kPipeUnselectedPower, 3);
  registers_.clear(Window::kPipe, kPipeUnselected, kPipeUnselectedReset);
  registers_.write(Window::kCore, kTestOverrides, 0);
  registers_.set(Window::kCore, kTestRun, kTestClock);
  registers_.set(Window::kCore, kTestRun, kTestEnable);

  selectPipe(kPipeDataUsb3, kPipeClockUsb3);
  registers_.clear(Window::kPipe, kPipeOverride, kPipeOverrideValid);
  registers_.clear(Window::kPipe, kPipeOverride, kPipeOverrideDetect);
  unlockPipe();
  return true;
}

bool Phy::disconnect() {
  if (registers_.read(Window::kPipe, kPipeLocked) & kPipeLockBit) {
    unlockPipe();
  }
  holdDetection();
  auto locked = lockPipe();
  selectPipe(kPipeDataStandIn, kPipeClockStandIn);
  unlockPipe();
  registers_.change(Window::kPipe, kPipeUnselected, kPipeUnselectedPower, 2);
  registers_.set(Window::kPipe, kPipeUnselected, kPipeUnselectedReset);
  return locked;
}

void Phy::stop() {
  (void)disconnect();
  (void)powerOff();
  registers_.clear(Window::kPipe, kControllerReset, kControllerResetOff);
  registers_.set(Window::kPipe, kControllerReset, kControllerClamp);
  usb2Off();
  lanes_ = Lanes::kNone;
  rate_.reset();
}
} // namespace desktop::apple_phy
