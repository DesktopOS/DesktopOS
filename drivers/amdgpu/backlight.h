/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU panel backlight
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <optional>

namespace desktop::amdgpu {

// The built-in panel's backlight, through the display engine's PWM, as amdgpu's
// dce_panel_cntl_set_backlight sets it when no display microcontroller does. Brightness is
// Output.setBrightness's level: 0 is the dimmest the panel stays lit at, 65535 the PWM's whole
// period. It can be switched off, as blanking does, without losing the level. See The backlight in
// the README.
class Backlight {
public:
  static constexpr uint16_t kBrightest = 0xffff;

  // The backlight firmware lit, which the driver takes over, or none if the PWM is off or has no
  // period, as when the display is not a built-in panel.
  static std::optional<Backlight> take(const Mmio &mmio);

  // take(), or where firmware left the PWM off, as when it left the panel dark, the PWM started at
  // the period dce_panel_cntl_hw_init gives it then, at full brightness. None if it would not run.
  static std::optional<Backlight> start(const Mmio &mmio);

  uint16_t level() const { return level_; }

  // Sets the level, shown at once unless the backlight is off.
  void set(uint16_t level);

  // Switches the backlight off, or back on at its level.
  void light(bool lit);

  // Before a suspend: switched off, and the PWM left alone until restore; a level set meanwhile is
  // kept for it.
  void suspend();

  // After waking reset the PWM: its period and controls written back as take found them, and the
  // backlight on at its level if it was on before the suspend.
  void restore();

private:
  Backlight(const Mmio &mmio, uint32_t period, unsigned bits, uint32_t control,
            uint32_t periodControl);

  // The share of the period the PWM is to be active for, as 16.16 fixed point.
  void program(uint32_t share);

  const Mmio *mmio_;
  uint32_t period_;
  unsigned bits_;
  // BL_PWM_CNTL and BL_PWM_PERIOD_CNTL as firmware left them.
  uint32_t control_;
  uint32_t periodControl_;
  uint16_t level_ = kBrightest;
  bool lit_ = true;
  bool suspended_ = false;
  bool litAtSuspend_ = false;
  bool warnedPending_ = false;
};
} // namespace desktop::amdgpu
