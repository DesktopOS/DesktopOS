/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The battery on the bar
 *   Desktop Core Program
 **********************************************************/
#include "holds.h"
#include "item.h"

#include <cstdio>

// The bar's battery on the build machine: what its icon shows and what its tooltip says, and the
// bookkeeping of holds that the tooltip lists.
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

  // Little left on battery is time-critical until power is connected.
  power::Battery low;
  low.installed = true;
  low.percent = 6;
  low.discharging = true;
  check(!power::almostEmpty(&low, false, false), "6 percent is not almost empty");
  low.critical = true;
  check(power::almostEmpty(&low, false, false), "a battery the firmware calls critical is");
  low.critical = false;
  low.percent = 5;
  check(power::almostEmpty(&low, false, false), "5 percent is almost empty");
  check(!power::almostEmpty(&low, true, true), "connecting power ends it");
  low.percent = 6;
  check(power::almostEmpty(&low, false, true), "a reading going up again does not end it");
  low.discharging = false;
  low.charging = true;
  check(!power::almostEmpty(&low, false, true) && !power::almostEmpty(nullptr, false, true),
        "charging or taking the battery out does");
  low.charging = false;
  low.discharging = true;
  low.percent = 255;
  check(!power::almostEmpty(&low, false, false), "no reading is not almost empty");
  low.percent = 4;
  state = power::batteryItem(&low, false, true, {}, true);
  check(state.status.state == window::StatusState::kCritical && state.name == "Battery: 4%" &&
            window::problemOf(state.status) == window::StatusProblem::kNone,
        "an almost empty battery's status is time-critical");
  check(power::batteryItem(&low, false, true).status == window::Status{},
        "any other has no status");

  // What holds the machine awake ends the tooltip, oldest first, and a display hold whose program
  // shows no window says so.
  std::vector<power::Holder> holders = {
      {.application = "Audio", .reason = "playing sound from Viewer"},
      {.application = "Viewer",
       .reason = "playing a video",
       .kind = power::HoldKind::kDisplay,
       .inEffect = false},
  };
  state = power::batteryItem(&battery, true, true, holders);
  check(says(state, "Audio keeps the machine awake: playing sound from Viewer\nViewer would keep "
                    "the screen on, but shows no window: playing a video"),
        "the tooltip lists the holders");
  holders[1].inEffect = true;
  check(power::describe(holders[1]) == "Viewer keeps the screen on: playing a video",
        "a display hold in effect keeps the screen on");
  check(!says(power::batteryItem(&battery, true, true), "keeps"),
        "without holders the tooltip lists none");

  // The service's bookkeeping: a program's display holds apply while it shows a window, any hold
  // in effect keeps the machine awake, and a program's holds are limited.
  power::Holds holds;
  check(!holds.awake(), "no holds keep nothing awake");
  auto screen = holds.add(7, power::HoldKind::kDisplay, "playing a video", "Viewer", 1);
  check(!holds.awake() && !holds.holders()[0].inEffect,
        "a display hold from a program showing no window keeps nothing awake");
  check(holds.displaySessions() == std::vector<uint64_t>{7}, "the compositor is told the program");
  uint64_t showing[] = {7};
  check(holds.show(showing) && holds.awake() && holds.holders()[0].inEffect,
        "once the program shows a window its display hold applies");
  check(!holds.show(showing), "the same programs showing change nothing");
  auto machine = holds.add(9, power::HoldKind::kMachine, "copying files", "Files", 2);
  holds.add(7, power::HoldKind::kDisplay, "presenting", "Viewer", 3);
  check(holds.displaySessions() == std::vector<uint64_t>{7} && holds.holders().size() == 3 &&
            holds.holders()[2].inEffect,
        "a program holding twice is named once, and a new hold sees what it shows");
  check(holds.show({}) && holds.awake(), "a machine hold applies whatever shows");
  check(holds.remove(machine) && !holds.remove(machine) && !holds.awake(),
        "releasing a hold forgets it once");
  check(holds.remove(screen) && holds.holders().size() == 1, "releasing leaves the others");
  for (size_t index = holds.holders().size(); index < power::Holds::kMostPerProgram; ++index) {
    check(holds.room(7), "a program may hold up to the limit");
    holds.add(7, power::HoldKind::kMachine, "holding", "Viewer", 4);
  }
  check(!holds.room(7) && holds.room(9), "the limit is each program's own");

  if (failures) {
    printf("%d check(s) failed.\n", failures);
    return 1;
  }
  printf("The bar's battery passed.\n");
  return 0;
}
