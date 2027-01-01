/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/power.h>
#include <base/stats.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>

// What a Mac's SMC says of the machine, by way of the services that pass it on: its battery, what
// it measures and the time. Of the stand-in for one and of a real one, so only that they make sense
// together. See drivers/README.md#a-macs-smc.
int useMacSmc() {
  using namespace desktop;
  int failures = 0;
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      base::logError("A Mac's SMC: %s.", message);
      ++failures;
    }
    return okay;
  };

  std::vector<stats::SensorDevice> devices;
  if (!check(stats::readSensors(devices), "the sensors could not be read")) {
    return failures;
  }
  const stats::SensorDevice *board = nullptr;
  for (const auto &device : devices) {
    if (device.driver == "driver.applesmc") {
      board = &device;
    }
  }
  if (!board) {
    printf("  No SMC of a Mac here.\n");
    return 0;
  }

  size_t temperatures = 0;
  size_t fans = 0;
  size_t powers = 0;
  for (const auto &reading : board->readings) {
    switch (reading.kind) {
    case stats::SensorKind::kTemperature:
      ++temperatures;
      check((reading.value > 0) && (reading.value < 120'000), "a temperature is out of all reason");
      break;
    case stats::SensorKind::kFan:
      ++fans;
      check((reading.value >= 0) && reading.high && (reading.value <= *reading.high * 11 / 10),
            "a fan turns faster than it can");
      break;
    case stats::SensorKind::kPower:
      ++powers;
      check(std::abs(reading.value) < 300'000, "the machine uses more power than it can");
      break;
    default:
      check(false, "a reading is of an unexpected kind");
    }
  }
  check(temperatures && fans && powers, "it measures no temperature, no fan or no power");

  power::Status status;
  if (check(power::readStatus(status), "the power status could not be read") &&
      check(status.batteries.size() == 1, "there is not one battery")) {
    const auto &battery = status.batteries.front();
    check(status.acPresent, "nothing says whether there is a charger");
    check(battery.installed && !battery.milliwattHours, "the battery is not there, or not in mAh");
    check(battery.percent <= 100, "its charge is not known");
    check(battery.designCapacity && battery.lastFull && battery.voltage,
          "what it holds or its voltage is not known");

    // The percentage is the SMC's own, which keeps a little of the charge back.
    auto measured = battery.lastFull ? int64_t{battery.remaining} * 100 / battery.lastFull : 0;
    check(std::abs(measured - battery.percent) <= 10, "its charge and percentage disagree");
    check(!battery.charging || !battery.discharging, "it is charging and in use at once");
    printf("  Battery at %u%%: %u of %u mAh, %u mV.\n", battery.percent, battery.remaining,
           battery.lastFull, battery.voltage);
  }

  constexpr time_t kSet = 1'577'836'800; // 2020-01-01
  check(time(nullptr) > kSet, "the time was not set");
  return failures;
}
