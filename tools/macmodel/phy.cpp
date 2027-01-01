/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: a port's PHY
 *   Desktop Tools
 **********************************************************/
#include "phy.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
constexpr uint64_t kFabric = 0;
constexpr uint64_t kPipe = 0x2a84000;
constexpr uint64_t kUsb2 = 0x2a90000;
constexpr uint64_t kCore = 0x3000000;
constexpr uint64_t kDisplay = 0x3050000;
constexpr uint64_t kCoreSize = 0x4c000;
constexpr uint64_t kDisplaySize = 0x8000;
constexpr uint64_t kSmallSize = 0x4000;

constexpr uint32_t kLaneModes = 0x48;
constexpr uint32_t kLanesDisplay = 0x492;
constexpr uint32_t kTestStatus = 0x9c;
constexpr uint32_t kSendCalibration = 0xa20;
constexpr uint32_t kCommonStatus = 0xa74;
constexpr uint32_t kPllCommand = 0x2000;
constexpr uint32_t kPllCount = 0x2080;
constexpr uint32_t kPllDividers = 0x2088;
constexpr uint32_t kDisplayControl = 0x7000;
constexpr uint32_t kDisplayClock = 0x7044;
constexpr uint32_t kDisplayClockLocked = 1u << 3;
constexpr uint32_t kPower = 0x20000;
constexpr uint32_t kPowerStatus = 0x20004;

constexpr uint64_t kPipeSelect = kPipe + 0x0c;
constexpr uint64_t kPipeLock = kPipe + 0x10;
constexpr uint64_t kPipeLocked = kPipe + 0x14;
constexpr uint64_t kControllerReset = kPipe + 0x1c;

constexpr uint32_t kPowerSmall = 1u << 0;
constexpr uint32_t kPowerBig = 1u << 1;
constexpr uint32_t kPowerParts = kPowerSmall | kPowerBig;
constexpr uint32_t kPowerClamp = 1u << 2;
constexpr uint32_t kPowerBusResetOff = 1u << 3;
constexpr uint32_t kPowerResetOff = 1u << 4;

// What its PLL is set to for each rate.
struct Rate {
  uint32_t rate;
  uint32_t count;
  uint32_t dividers;
};
constexpr Rate kRates[] = {{0x06, 0x21c, 0x656600},
                           {0x0a, 0x1c2, 0x655200},
                           {0x14, 0x1c2, 0x454800},
                           {0x1e, 0x2a3, 0x464800}};

bool within(uint64_t address, uint64_t base, uint64_t size) {
  return (address >= base) && (address < base + size);
}
} // namespace

uint32_t Kept::at(uint64_t address) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (each_[i].address == address) {
      return each_[i].value;
    }
  }
  return 0;
}

void Kept::set(uint64_t address, uint32_t value) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (each_[i].address == address) {
      each_[i].value = value;
      return;
    }
  }
  if (count_ == kMost) {
    fail("more registers of a port written than are kept, at", address);
  }
  each_[count_++] = {address, value};
}

bool Phy::has(uint64_t address) const {
  return inCore(address) || within(address, base_ + kDisplay, kDisplaySize) ||
         within(address, base_ + kFabric, kSmallSize) ||
         within(address, base_ + kUsb2, kSmallSize) || within(address, base_ + kPipe, kSmallSize);
}

bool Phy::inCore(uint64_t address) const { return within(address, base_ + kCore, kCoreSize); }
uint32_t Phy::core(uint32_t at) const { return kept_.at(base_ + kCore + at); }
bool Phy::hasPower() const { return (core(kPower) & (kPowerParts | kPowerClamp)) == kPowerParts; }
bool Phy::holds() const { return !(kept_.at(base_ + kControllerReset) & 1); }
bool Phy::runs() const {
  return hasPower() && (core(kPower) & kPowerResetOff) && (kept_.at(base_ + kUsb2) == 2);
}

uint32_t Phy::displayRate() const {
  if (!hasPower() || ((core(kLaneModes) & 0xfff) != kLanesDisplay)) {
    return 0;
  }
  for (const auto &each : kRates) {
    if (((core(kPllCount) & 0x3ff) == each.count) && (core(kPllDividers) == each.dividers)) {
      return each.rate;
    }
  }
  return 0;
}

uint32_t Phy::read(uint64_t address) const {
  if (address == base_ + kPipeLocked) {
    return kept_.at(base_ + kPipeLock) & 1;
  }
  if (!inCore(address)) {
    return kept_.at(address);
  }
  auto at = static_cast<uint32_t>(address - base_ - kCore);
  if (at == kPowerStatus) {
    return core(kPower) & kPowerParts;
  }
  if ((at < kPower) && (at != kTestStatus) && (at != kDisplayControl) && !hasPower()) {
    fail("a port's PHY used without its power, at", address);
  }
  switch (at) {
  case kTestStatus:
  case kCommonStatus:
    return 1;
  case kSendCalibration:
    return 5u << 20;
  case kPllCommand:
    // A command is taken as soon as it is sent.
    return core(at) | ((core(at) & 1) << 1);
  case kDisplayClock:
    return core(kPllCount) ? kDisplayClockLocked : 0;
  default:
    return core(at);
  }
}

void Phy::write(uint64_t address, uint32_t value) {
  auto was = kept_.at(address);
  if (address == base_ + kCore + kPower) {
    if ((value & kPowerBig) && !(value & kPowerSmall)) {
      fail("the larger part of the PHY's power on without the smaller,", value);
    }
    if (!(value & kPowerClamp) && (was & kPowerClamp) && ((value & kPowerParts) != kPowerParts)) {
      fail("the PHY connected without its power,", value);
    }
    if ((value & kPowerResetOff) && (~value & (kPowerParts | kPowerBusResetOff))) {
      fail("the PHY let out of reset without its power,", value);
    }
  } else if (inCore(address) && (address < base_ + kCore + kPower)) {
    if (!hasPower() && (address != base_ + kCore + kDisplayControl)) {
      fail("a port's PHY set up without its power, at", address);
    }
  } else if (address == base_ + kPipeSelect) {
    if (!holds() && !(kept_.at(base_ + kPipeLock) & 1)) {
      fail("the USB controller's pipe moved while it was not locked,", value);
    }
  } else if (address == base_ + kControllerReset) {
    if (holds() && (value & 1) && !hasPower()) {
      fail("the USB controller let out of reset without its PHY,", value);
    }
  }
  kept_.set(address, value);
}
} // namespace desktop::macmodel
