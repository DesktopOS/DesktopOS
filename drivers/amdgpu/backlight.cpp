/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU panel backlight
 *   Desktop Drivers
 **********************************************************/
#include "backlight.h"

#include <algorithm>
#include <base/log.h>
#include <chrono>

namespace desktop::amdgpu {
namespace {
// The whole period as 16.16 fixed point.
constexpr uint32_t kWholePeriod = 0x10000;

// The share of the period level 0 is: amdgpu's default minimum input signal, 12 of 255, which it
// uses when the platform's ATIF gives none. Below it a panel may go dark.
constexpr uint32_t kDimmestShare = 12 * kWholePeriod / 255;

// How long dce_panel_cntl_set_backlight waits for the new count to leave the group lock is 10 ms;
// this waits less, since the wait spins in the driver's only thread.
constexpr auto kPendingTimeout = std::chrono::milliseconds(1);

uint32_t shareOf(uint16_t level) {
  return kDimmestShare + static_cast<uint32_t>(uint64_t{level} * (kWholePeriod - kDimmestShare) /
                                               Backlight::kBrightest);
}

uint16_t levelOf(uint32_t share) {
  if (share <= kDimmestShare) {
    return 0;
  }
  auto level =
      uint64_t{share - kDimmestShare} * Backlight::kBrightest / (kWholePeriod - kDimmestShare);
  return static_cast<uint16_t>(std::min<uint64_t>(level, Backlight::kBrightest));
}
} // namespace

Backlight::Backlight(const Mmio &mmio, uint32_t period, unsigned bits, uint32_t control,
                     uint32_t periodControl)
    : mmio_(&mmio), period_(period), bits_(bits), control_(control), periodControl_(periodControl) {
}

// dce_panel_cntl_hw_init, keeping the period firmware set: the BIOS is told the driver sets the
// brightness, and the PWM output is on. Firmware's level is read back as dce_get_16_bit_backlight
// reads it.
std::optional<Backlight> Backlight::take(const Mmio &mmio) {
  auto control = mmio.read(kBlPwmCntl);
  auto periodControl = mmio.read(kBlPwmPeriodCntl);
  auto bits = (periodControl >> kBlPeriodBitCountShift) & kBlPeriodBitCountMask;
  if (!bits) {
    bits = 16;
  }
  auto period = periodControl & kBlPeriodMask & ((1u << bits) - 1);
  if (!(control & kBlPwmEnable) || !period) {
    base::logInfo("Firmware left no backlight PWM running (control %08x, period %08x); the "
                  "display has no brightness to set.",
                  control, periodControl);
    return std::nullopt;
  }

  Backlight backlight(mmio, period, bits, control, periodControl);
  auto share = static_cast<uint32_t>((uint64_t{control & kBlActiveCountMask} << bits) / period);
  backlight.level_ = levelOf(share);
  mmio.modify(kBiosScratch2, 0, kBiosDriverBrightness);
  base::logInfo("Taking over the panel backlight: control %08x, period %08x, lock %08x, display "
                "microcontroller %x; firmware left it at %u/65535.",
                control, periodControl, mmio.read(kBlPwmGroupLock), mmio.read(kDcDmcuScratch),
                backlight.level_);
  return backlight;
}

std::optional<Backlight> Backlight::start(const Mmio &mmio) {
  if (auto taken = take(mmio)) {
    return taken;
  }
  // dce_panel_cntl_hw_init's values for a PWM the video BIOS did not set up: a period of 4000 with
  // 12 integer bits, the whole of it active.
  constexpr uint32_t kDefaultControl = 0x8000fa00;
  constexpr uint32_t kDefaultPeriodControl = 0x000c0fa0;
  base::logInfo("Starting the panel backlight's PWM.");
  mmio.write(kBlPwmCntl, kDefaultControl);
  mmio.write(kBlPwmPeriodCntl, kDefaultPeriodControl);
  mmio.modify(kBlPwmGroupLock, kBlGroupLock, 0);
  return take(mmio);
}

void Backlight::set(uint16_t level) {
  level_ = level;
  if (lit_ && !suspended_) {
    program(shareOf(level));
  }
}

void Backlight::light(bool lit) {
  if (lit == lit_) {
    return;
  }
  lit_ = lit;
  if (!suspended_) {
    program(lit ? shareOf(level_) : 0);
  }
}

void Backlight::suspend() {
  litAtSuspend_ = lit_;
  light(false);
  suspended_ = true;
}

void Backlight::restore() {
  suspended_ = false;
  mmio_->write(kBlPwmPeriodCntl, periodControl_);
  mmio_->write(kBlPwmCntl, control_ & ~kBlActiveCountMask);
  mmio_->modify(kBiosScratch2, 0, kBiosDriverBrightness);
  lit_ = false;
  light(litAtSuspend_);
}

// The active count is the share of the period, shifted so the period's integer bits are the top of
// its 16, and rounded by the next bit down. It is written under the group lock, released only once
// written, with the timing generator's master lock ignored so a flip's lock never holds it.
void Backlight::program(uint32_t share) {
  auto active = uint64_t{share} * period_;
  auto count =
      static_cast<uint32_t>(active >> bits_) + static_cast<uint32_t>((active >> (bits_ - 1)) & 1);
  count = std::min(count, kBlActiveCountMask);

  mmio_->modify(kBlPwmGroupLock, kBlGroupIgnoreMasterLock | kBlGroupLock,
                kBlGroupIgnoreMasterLock | kBlGroupLock);
  mmio_->modify(kBlPwmCntl, kBlActiveCountMask, count);
  mmio_->modify(kBlPwmGroupLock, kBlGroupLock, 0);

  auto deadline = std::chrono::steady_clock::now() + kPendingTimeout;
  while (mmio_->read(kBlPwmGroupLock) & kBlGroupUpdatePending) {
    if (std::chrono::steady_clock::now() >= deadline) {
      if (!warnedPending_) {
        warnedPending_ = true;
        base::logWarning("The backlight's count %04x was still pending after the group lock was "
                         "released (lock %08x, control %08x).",
                         count, mmio_->read(kBlPwmGroupLock), mmio_->read(kBlPwmCntl));
      }
      break;
    }
  }
  base::logDebug("The backlight's active count is %04x of period %x (%u integer bits).", count,
                 period_, bits_);
}
} // namespace desktop::amdgpu
