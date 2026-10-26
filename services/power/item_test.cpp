/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The battery on the bar
 *   Desktop Core Program
 **********************************************************/
#include "item.h"

#include <cstdio>

// The bar's battery on the build machine: what its icon shows and what its tooltip says.
namespace {
using namespace desktop;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

bool says(const bar::State &state, const char *text) {
  return state.tooltip.find(text) != std::string::npos;
}
} // namespace

int main() {
  check(!power::batteryItem(nullptr, true, true).shown, "no battery means no battery icon");

  power::Battery battery;
  battery.installed = true;
  battery.percent = 62;
  auto state = power::batteryItem(&battery, false, true);
  check(state.shown && state.icon.picture == bar::Picture::Battery && state.icon.value == 0.62f &&
            state.popup == bar::Popup::None,
        "a battery is a reading filled to its charge");
  check(state.name == "Battery: 62%", "the battery's name gives its charge");

  battery.lastFull = 40000;
  battery.designCapacity = 50000;
  battery.rate = 10000;
  battery.seconds = 7200;
  battery.discharging = true;
  state = power::batteryItem(&battery, false, true);
  check(says(state, "80% of design") && says(state, "Rate: 10.00 W") &&
            says(state, "remaining: 2 h 00 min"),
        "the tooltip reports capacity, rate and an estimated remaining time");
  battery.milliwattHours = false;
  battery.rate = 1000;
  battery.voltage = 12000;
  check(says(power::batteryItem(&battery, false, true), "Rate: 12.00 W"),
        "battery current is converted to watts with the reported voltage");
  battery.voltage = 0;
  check(says(power::batteryItem(&battery, false, true), "Rate: 1000 mA"),
        "battery current keeps its units when the voltage is unknown");
  battery.rate = 0;
  battery.seconds = 0;
  state = power::batteryItem(&battery, false, true);
  check(says(state, "Rate: unknown") && !says(state, "Estimated time"),
        "an unknown rate claims no estimated remaining time");
  check(says(power::batteryItem(&battery, false, false), "AC adapter: unavailable"),
        "a machine without an adapter says so");

  // A reading the firmware would not give is no reading rather than empty.
  battery.percent = 255;
  check(power::batteryItem(&battery, false, true).icon.value < 0,
        "255 percent is no reading, not an empty battery");

  // The adapter's state decides the plug whatever the charge; charging shows the bolt.
  battery.percent = 90;
  state = power::batteryItem(&battery, true, true);
  check(state.icon.supply == bar::Supply::Mains && state.name == "Battery: 90%, plugged in",
        "a battery short of full on mains power shows the plug");
  battery.percent = 100;
  check(power::supply(battery, true) == bar::Supply::Mains,
        "a full battery on mains power shows the plug");
  check(power::supply(battery, false) == bar::Supply::Battery,
        "a full battery without mains shows its percentage");
  battery.charging = true;
  check(power::supply(battery, true) == bar::Supply::Charging, "a charging battery shows the bolt");

  if (failures) {
    printf("%d check(s) failed.\n", failures);
    return 1;
  }
  printf("The bar's battery passed.\n");
  return 0;
}
