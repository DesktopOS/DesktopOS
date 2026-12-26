/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel panel power and backlight
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "plan.h"
#include "registers.h"
#include "vbt.h"

#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <cstdint>

namespace desktop::intel_gpu {

// The built-in panel's power sequencer and its backlight's PWM, as Linux's intel_pps.c and
// intel_backlight.c drive them.
class PanelPower {
public:
  PanelPower(base::Executor &executor, const Mmio &mmio) : executor_(executor), mmio_(mmio) {}

  // The sequencer's delays, from the registers and the VBT's, and the sequencer's registers
  // programmed with them, as pps_init_delays and pps_init_registers do.
  PanelDelays setup(const vbt::PowerSequence *vbt);

  // Whether the panel has its power.
  bool on() const;

  // Power on, after the power cycle's delay since it went off, and to the end of the power-up
  // sequence. False, after logging it, if it did not come on.
  base::Async<bool> turnOn(const PanelDelays &delays);
  // And off, with the backlight's enable. Always true.
  base::Async<bool> turnOff(const PanelDelays &delays);

  // The backlight on at `duty`, once the panel has had its delay since power came on. Always true.
  base::Async<bool> lightBacklight(const PanelPlan &plan, uint32_t duty);
  // And off, waiting its delay before the PWM stops. Always true.
  base::Async<bool> darkenBacklight(const PanelDelays &delays);
  void setDuty(uint32_t duty);

private:
  base::Executor &executor_;
  const Mmio &mmio_;
  // When power last went off, for the power cycle's delay, and on, for the backlight's.
  base::MonotonicClock::time_point turnedOff_{};
  base::MonotonicClock::time_point turnedOn_{};
};
} // namespace desktop::intel_gpu
