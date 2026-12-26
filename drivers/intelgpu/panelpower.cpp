/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel panel power and backlight
 *   Desktop Drivers
 **********************************************************/
#include "panelpower.h"

#include "wait.h"

#include <algorithm>
#include <base/log.h>
#include <chrono>

namespace desktop::intel_gpu {
using namespace std::chrono_literals;
using namespace reg;

PanelDelays PanelPower::setup(const vbt::PowerSequence *vbt) {
  constexpr uint32_t kFieldMask = 0x1fff;
  auto on = mmio_.read(kPanelOnDelays);
  auto off = mmio_.read(kPanelOffDelays);
  auto control = mmio_.read(kPanelControl);
  auto cycleField = (control & kPowerCycleMask) >> kPowerCycleShift;
  vbt::PowerSequence current{.powerUp = (on >> 16) & kFieldMask,
                             .backlightOn = on & kFieldMask,
                             .backlightOff = off & kFieldMask,
                             .powerDown = (off >> 16) & kFieldMask,
                             .powerCycle = cycleField ? (cycleField - 1) * 1000 : 0};
  vbt::PowerSequence fromVbt = vbt ? *vbt : vbt::PowerSequence{};
  // eDP 1.3's limits, in 100 us units.
  const vbt::PowerSequence spec{2100, 500, 500, 5000, 5100};
  auto choose = [](uint32_t current, uint32_t vbt, uint32_t spec) {
    auto chosen = std::max(current, vbt);
    return chosen ? chosen : spec;
  };
  vbt::PowerSequence chosen{
      .powerUp = choose(current.powerUp, fromVbt.powerUp, spec.powerUp),
      .backlightOn = choose(current.backlightOn, fromVbt.backlightOn, spec.backlightOn),
      .backlightOff = choose(current.backlightOff, fromVbt.backlightOff, spec.backlightOff),
      .powerDown = choose(current.powerDown, fromVbt.powerDown, spec.powerDown),
      .powerCycle = choose(current.powerCycle, fromVbt.powerCycle, spec.powerCycle)};
  auto milliseconds = [](uint32_t units) { return (units + 9) / 10; };
  PanelDelays delays{.powerUp = milliseconds(chosen.powerUp),
                     .backlightOn = milliseconds(chosen.backlightOn),
                     .backlightOff = milliseconds(chosen.backlightOff),
                     .powerDown = milliseconds(chosen.powerDown),
                     .powerCycle = milliseconds(chosen.powerCycle)};

  // pps_init_registers: the backlight's delays are the driver's to wait, so one unit each, and the
  // power cycle in whole tenths of a second.
  mmio_.write(kPanelOnDelays, (chosen.powerUp << 16) | 1);
  mmio_.write(kPanelOffDelays, (chosen.powerDown << 16) | 1);
  auto cycle = (chosen.powerCycle + 999) / 1000 + 1;
  mmio_.modify(kPanelControl, kPowerCycleMask, (cycle << kPowerCycleShift) & kPowerCycleMask);
  return delays;
}

bool PanelPower::on() const { return mmio_.read(kPanelStatus) & kPanelOn; }

// intel_pps's panel on: the power cycle's delay since power went off, then power and the reset
// line on, and the sequencer's power-up sequence to its end.
base::Async<bool> PanelPower::turnOn(const PanelDelays &delays) {
  if (on()) {
    co_return true;
  }
  auto since = base::MonotonicClock::now() - turnedOff_;
  auto cycle = std::chrono::milliseconds(delays.powerCycle);
  if (since < cycle) {
    co_await sleepFor(executor_,
                      std::chrono::duration_cast<std::chrono::microseconds>(cycle - since));
  }
  constexpr uint32_t kCycleWaitMask =
      kPanelOn | kPanelSequenceMask | kPanelCycleActive | kPanelStateMask;
  (void)co_await pollFor(executor_, mmio_, kPanelStatus, kCycleWaitMask, 0, 5s, 10ms);
  mmio_.modify(kPanelControl, 0, kPanelPowerOn | kPanelPowerReset);
  turnedOn_ = base::MonotonicClock::now();
  constexpr uint32_t kOnWaitMask = kPanelOn | kPanelSequenceMask | kPanelStateMask;
  if (!co_await pollFor(executor_, mmio_, kPanelStatus, kOnWaitMask, kPanelOn | kPanelOnIdle, 5s,
                        10ms)) {
    base::logError("The panel's power did not come on (PP_STATUS %08x).", mmio_.read(kPanelStatus));
    co_return false;
  }
  co_return true;
}

base::Async<bool> PanelPower::turnOff(const PanelDelays &delays) {
  mmio_.modify(kPanelControl, kPanelPowerOn | kPanelPowerReset | kForceVdd | kBacklightEnable, 0);
  constexpr uint32_t kOffWaitMask = kPanelOn | kPanelSequenceMask;
  if (!co_await pollFor(executor_, mmio_, kPanelStatus, kOffWaitMask, 0,
                        std::chrono::milliseconds(std::max<uint32_t>(delays.powerDown * 4, 500)),
                        5ms)) {
    base::logError("The panel's power did not go off (PP_STATUS %08x).", mmio_.read(kPanelStatus));
  }
  turnedOff_ = base::MonotonicClock::now();
  co_return true;
}

base::Async<bool> PanelPower::lightBacklight(const PanelPlan &plan, uint32_t duty) {
  auto since = base::MonotonicClock::now() - turnedOn_;
  auto wanted = std::chrono::milliseconds(plan.delays.backlightOn);
  if (since < wanted) {
    co_await sleepFor(executor_,
                      std::chrono::duration_cast<std::chrono::microseconds>(wanted - since));
  }
  mmio_.write(kPwmControl, 0);
  mmio_.write(kPwmPeriod, plan.pwmPeriod);
  mmio_.write(kPwmDuty, duty);
  (void)mmio_.read(kPwmControl);
  mmio_.write(kPwmControl, kPwmEnable);
  mmio_.modify(kPanelControl, 0, kBacklightEnable);
  co_return true;
}

base::Async<bool> PanelPower::darkenBacklight(const PanelDelays &delays) {
  if (mmio_.read(kPanelControl) & kBacklightEnable) {
    mmio_.modify(kPanelControl, kBacklightEnable, 0);
    co_await sleepFor(executor_, std::chrono::milliseconds(delays.backlightOff));
  }
  mmio_.write(kPwmDuty, 0);
  mmio_.write(kPwmControl, 0);
  co_return true;
}

void PanelPower::setDuty(uint32_t duty) { mmio_.write(kPwmDuty, duty); }
} // namespace desktop::intel_gpu
