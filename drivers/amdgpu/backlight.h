/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// Display.setBrightness's level: 0 is the dimmest the panel stays lit at, 65535 the PWM's whole
// period. It can be switched off, as blanking does, without losing the level. See The backlight in
// the README.
class Backlight {
public:
  static constexpr uint16_t kBrightest = 0xffff;

  // The backlight firmware lit, which the driver takes over, or none if the PWM is off or has no
  // period, as when the display is not a built-in panel.
  static std::optional<Backlight> take(const Mmio &mmio);

  uint16_t level() const { return level_; }

  // Sets the level, shown at once unless the backlight is off.
  void set(uint16_t level);

  // Switches the backlight off, or back on at its level.
  void light(bool lit);

private:
  Backlight(const Mmio &mmio, uint32_t period, unsigned bits);

  // The share of the period the PWM is to be active for, as 16.16 fixed point.
  void program(uint32_t share);

  const Mmio *mmio_;
  uint32_t period_;
  unsigned bits_;
  uint16_t level_ = kBrightest;
  bool lit_ = true;
  bool warnedPending_ = false;
};
} // namespace desktop::amdgpu
