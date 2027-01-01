/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The USB controller behind a Mac's USB-C port
 *   Desktop Drivers
 **********************************************************/
#include "core.h"

namespace desktop::apple_usb {
namespace {
constexpr uint32_t kControl = 0xc110;
constexpr uint32_t kControlNoClockGating = 1u << 0;
constexpr uint32_t kControlNoScramble = 1u << 3;
constexpr uint32_t kControlScaleDown = 3u << 4;
constexpr uint32_t kControlRole = 3u << 12;
constexpr uint32_t kControlHost = 1u << 12;

// How many periods of its standby clock the controller takes for one of 16 kHz, by which it times
// the link while it is idle. That clock runs at 171 kHz, and a reset leaves a number for one of
// 25 MHz. A port then looks for a USB 3 device every 1.5 s, and misses one that tries USB 3 in
// between. With this it looks every 15 ms, where USB 3 has it wait between 12 and 18.
constexpr uint32_t kControlStandby = 0x1fffu << 19;
constexpr uint32_t kControlStandbyScale = 13u << 19;

// "U3", "31" or "32" and then the version, or nothing known for a controller without a clock.
constexpr uint32_t kIdentity = 0xc120;
constexpr uint32_t kIdentityKind = 0xffff0000;
constexpr uint32_t kIdentityUsb3 = 0x55330000;
constexpr uint32_t kIdentityUsb31 = 0x33310000;
constexpr uint32_t kIdentityUsb32 = 0x33320000;

constexpr uint32_t kUsb2Phy = 0xc200;
constexpr uint32_t kUsb2PhyRests = 1u << 6;
constexpr uint32_t kUsb2PhySleeps = 1u << 8;
constexpr uint32_t kUsb3Phy = 0xc2c0;
constexpr uint32_t kUsb3PhyRests = 1u << 17;
constexpr uint32_t kUsb3PhyOddExit = 1u << 27;

// The device side's control, whose reset covers what the host side's own does not.
constexpr uint32_t kDeviceControl = 0xc704;
constexpr uint32_t kDeviceReset = 1u << 30;
constexpr uint32_t kDeviceRuns = 1u << 31;
constexpr uint32_t kResetPatience = 200000;

// A USB 3.1 controller is not to be touched for this long after its reset.
constexpr uint32_t kResetRecovery = 50000;

// Apple's own registers, after the controller's: timings of the link, whose values are Apple's.
constexpr struct {
  uint32_t at;
  uint32_t mask;
  uint32_t value;
} kLinkTimings[] = {
    {0xcd38, 0xffffffff, 0x0f800f80},
    {0xcd3c, 0xffffffff, 0x0fc00fc0},
    {0xcd40, 0x00ffffff, 0x00140a10},
};
} // namespace

// Whether the controller may put its PHYs in their low power states. It may not while it changes
// roles, and has to for them to be turned off.
void Core::restPhys(bool rest) {
  registers_.change(Window::kController, kUsb3Phy, kUsb3PhyRests, rest ? kUsb3PhyRests : 0);
  registers_.change(Window::kController, kUsb2Phy, kUsb2PhyRests, rest ? kUsb2PhyRests : 0);
}

bool Core::start() {
  identity_ = registers_.read(Window::kController, kIdentity);
  auto kind = identity_ & kIdentityKind;
  if ((kind != kIdentityUsb3) && (kind != kIdentityUsb31) && (kind != kIdentityUsb32)) {
    return false;
  }

  registers_.clear(Window::kController, kUsb3Phy, kUsb3PhyOddExit);
  registers_.set(Window::kController, kUsb2Phy, kUsb2PhySleeps);
  restPhys(true);

  registers_.change(Window::kController, kDeviceControl, kDeviceRuns, kDeviceReset);
  if (!registers_.await(Window::kController, kDeviceControl, kDeviceReset, 0, kResetPatience)) {
    return false;
  }
  if (kind != kIdentityUsb3) {
    registers_.pause(kResetRecovery);
  }

  registers_.clear(Window::kController, kControl,
                   kControlScaleDown | kControlNoScramble | kControlNoClockGating);
  registers_.change(Window::kController, kControl, kControlStandby, kControlStandbyScale);
  for (const auto &timing : kLinkTimings) {
    registers_.change(Window::kController, timing.at, timing.mask, timing.value);
  }
  return true;
}

void Core::host() {
  restPhys(false);
  registers_.change(Window::kController, kControl, kControlRole, kControlHost);
  restPhys(true);
}

void Core::stop() { restPhys(true); }
} // namespace desktop::apple_usb
