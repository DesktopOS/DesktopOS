/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The battery on the bar
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <base/power.h>
#include <cstdio>
#include <string>
#include <vector>

// The bar item the Power service publishes as `bar.battery` (library/bar/README.md): the first
// installed battery's charge, with what powers the machine in its middle, and a tooltip describing
// it, and what holds the machine awake, and a time-critical status once it is almost empty. A
// reading only; pressing it does nothing. See services/power.md#the-battery-on-the-bar.
namespace desktop::power {

// The charge as a fraction, or negative when the firmware reports no reading. A percent of 255 is
// not empty; see services/power/power.capnp.
inline float charge(const Battery &battery) {
  return battery.percent > 100 ? -1.0f : static_cast<float>(battery.percent) / 100.0f;
}

// What the icon shows in its middle. Charging takes priority; otherwise an online AC adapter shows
// the plug whatever the charge.
inline bar::Supply supply(const Battery &battery, bool mains) {
  if (battery.charging) {
    return bar::Supply::Charging;
  }
  return mains ? bar::Supply::Mains : bar::Supply::Battery;
}

// What names the icon.
inline std::string batteryName(const Battery &battery, bool mains) {
  if (battery.percent > 100) {
    return "Battery: no reading";
  }
  auto name = "Battery: " + std::to_string(battery.percent) + "%";
  switch (supply(battery, mains)) {
  case bar::Supply::Charging:
    return name + ", charging";
  case bar::Supply::Mains:
    return name + ", plugged in";
  case bar::Supply::Battery:
    break;
  }
  return name;
}

// The charge and power state, the adapter, the model and serial, the capacities, the rate and the
// time it gives, and the voltage. Missing readings are left out or said to be unknown; a rate in
// mA stays one when the voltage is unknown.
inline std::string batteryTooltip(const Battery &battery, bool mains, bool acPresent) {
  std::string text = batteryName(battery, mains);
  if (battery.percent > 100) {
    if (battery.charging) {
      text += ", charging";
    } else if (mains) {
      text += ", plugged in";
    }
  }
  if (!battery.charging && battery.discharging) {
    text += ", discharging";
  } else if (!battery.charging && !mains) {
    text += ", idle";
  }
  if (battery.critical) {
    text += " (critical)";
  }
  text += "\nAC adapter: ";
  text += !acPresent ? "unavailable" : mains ? "online" : "offline";
  if (!battery.model.empty()) {
    text += "\nModel: " + battery.model;
  }
  if (!battery.serial.empty()) {
    text += "\nSerial: " + battery.serial;
  }
  const char *unit = battery.milliwattHours ? " mWh" : " mAh";
  if (battery.lastFull) {
    text += "\nCharge: " + std::to_string(battery.remaining) + " / " +
            std::to_string(battery.lastFull) + unit;
  }
  if (battery.designCapacity) {
    text += "\nDesign capacity: " + std::to_string(battery.designCapacity) + unit;
    if (battery.lastFull) {
      text += " (full charge " +
              std::to_string(uint64_t(battery.lastFull) * 100 / battery.designCapacity) +
              "% of design)";
    }
  }
  char value[96];
  if (battery.rate) {
    if (battery.milliwattHours || battery.voltage) {
      double watts = battery.milliwattHours ? battery.rate / 1000.0
                                            : double(battery.rate) * battery.voltage / 1000000.0;
      std::snprintf(value, sizeof(value), "\nRate: %.2f W", watts);
      text += value;
    } else {
      text += "\nRate: " + std::to_string(battery.rate) + " mA";
    }
  } else {
    text += "\nRate: unknown";
  }
  if (battery.seconds && (battery.charging || battery.discharging)) {
    std::snprintf(value, sizeof(value), "\nEstimated time %s: %u h %02u min",
                  battery.charging ? "to full" : "remaining", battery.seconds / 3600,
                  (battery.seconds / 60) % 60);
    text += value;
  }
  if (battery.voltage) {
    std::snprintf(value, sizeof(value), "\nVoltage: %.2f V", battery.voltage / 1000.0);
    text += value;
  }
  return text;
}

// The charge, in percent, at which a battery is almost empty.
inline constexpr uint8_t kAlmostEmpty = 5;

// Whether the battery is almost empty: discharging, with little left by its charge or by the
// firmware's word, and from then until power is connected, though its reading may go up again.
// `was` is the last answer.
inline bool almostEmpty(const Battery *battery, bool mains, bool was) {
  if (!battery || mains || battery->charging) {
    return false;
  }
  return was || (battery->discharging && (battery->percent <= kAlmostEmpty || battery->critical));
}

// The item for the first installed battery, or an absent one without a battery. The tooltip ends
// with what holds the machine or the screen awake, oldest first. The line of one almost empty stays
// the same as the charge falls, so that dismissing it lasts; the item's name has the charge.
inline bar::State batteryItem(const Battery *battery, bool mains, bool acPresent,
                              const std::vector<Holder> &holders = {}, bool almostEmpty = false) {
  bar::State state;
  if (!battery) {
    return state;
  }
  state.shown = true;
  state.name = batteryName(*battery, mains);
  state.icon.picture = bar::Picture::Battery;
  state.icon.value = charge(*battery);
  state.icon.supply = supply(*battery, mains);
  state.tooltip = batteryTooltip(*battery, mains, acPresent);
  for (const auto &holder : holders) {
    state.tooltip += "\n" + describe(holder);
  }
  if (almostEmpty) {
    state.status.state = window::StatusState::kCritical;
    state.status.line = "Connect power.";
  }
  return state;
}

} // namespace desktop::power
