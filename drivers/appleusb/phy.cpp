/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The PHY of a Mac's USB-C port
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
namespace desktop::apple_usb {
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
constexpr uint32_t kCrossbarDisplay = 0xfff << 5;
constexpr uint32_t kCrossbarDisplayOne = 0x008 << 5;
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

constexpr uint32_t kDisplayControl = 0x7000;
constexpr uint32_t kDisplayLaneReset = 1u << 2;
constexpr uint32_t kDisplayClocks = 7u << 13;

// Each lane's receiver, where a DisplayPort lane is taken from the USB controller's hands.
constexpr uint32_t kLaneState[2] = {0x9010, 0x10010};
constexpr uint32_t kLaneStateOverride = 1u << 0;
constexpr uint32_t kLaneStateRequest = 1u << 9;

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

// The DisplayPort window: the side channel, which stays off.
constexpr uint32_t kAuxConfiguration = 0x0000;
constexpr uint32_t kAuxConfigurationOff = 1u << 4;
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

  registers_.set(Window::kCore, kUsbPllClocks, kUsbPllPipeClock);
  registers_.set(Window::kCore, kUsbPllClocks, kUsbPllReference);
  configureLanes(lanes, flipped);
  registers_.set(Window::kCore, kPower, kPowerResetOff);
  lanes_ = lanes;
  return true;
}

// The lanes USB 3 does not use are set up for DisplayPort even with none there: as USB 3's, they
// keep it from working.
void Phy::configureLanes(Lanes lanes, bool flipped) {
  auto usb3 = lanes == Lanes::kUsb3;
  for (unsigned lane = 0; lane < 2; ++lane) {
    auto mode = !usb3 ? kLaneOff : ((lane == 1) != flipped) ? kLaneDisplay : kLaneUsb3;
    registers_.change(Window::kCore, kLaneModes, kLaneModeMask << (lane * kLaneModeBits),
                      mode << (lane * kLaneModeBits));
  }
  registers_.change(Window::kCore, kCrossbar, kCrossbarProtocol,
                    (usb3 ? kProtocolUsb3Display : kProtocolUsb3) |
                        (flipped ? kProtocolFlipped : 0));
  registers_.change(Window::kCore, kMisc, kMiscSwap, (usb3 && flipped) ? kMiscSwap : 0);
  registers_.change(Window::kCore, kCrossbar, kCrossbarDisplay, usb3 ? kCrossbarDisplayOne : 0);
  registers_.clear(Window::kCore, kCrossbar, kCrossbarDisplayBoth);
  for (unsigned lane = 0; lane < 2; ++lane) {
    setLane(lane, usb3 && ((lane == 1) != flipped));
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
}
} // namespace desktop::apple_usb
