/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/power.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/stats.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <device.rpc.h>
#include <gpio.rpc.h>
#include <string>
#include <utility>

namespace desktop {
namespace {
constexpr const char *kDriver = "driver.applesmc";

// The pins the SMC switches power with, which its driver presents, or an invalid channel.
base::Channel openPins() {
  auto opened = base::openService("devices");
  if (!opened.ok()) {
    return {};
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(transport);
  auto request = devices.describeRequest();
  request.setClass("gpio");
  auto described = request.send().wait();
  if (!described.ok()) {
    return {};
  }
  for (auto device : described.results().getDevices()) {
    if (device.getDriver() == kDriver) {
      auto open = devices.openRequest();
      open.setName(device.getName());
      auto pins = open.send().wait();
      return pins.ok() ? pins.handles.device.take() : base::Channel();
    }
  }
  return {};
}

// What came of driving one of them.
SystemCallError drive(rpc::Gpio::Client &pins, uint16_t pin, bool high) {
  auto request = pins.driveRequest();
  request.setPin(pin);
  request.setHigh(high);
  return request.send().wait().status();
}
} // namespace
} // namespace desktop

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
    if (device.driver == kDriver) {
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

  // The wireless card's power may be turned on, and nothing else of what the SMC switches.
  if (auto channel = openPins(); check(channel.valid(), "it has no pins")) {
    constexpr uint16_t kWireless = 0x0d;
    constexpr uint16_t kCardReader = 0x1a;
    base::rpc::Client transport(std::move(channel), rpc::Gpio::kInterfaceId);
    rpc::Gpio::Client pins(transport);
    check(drive(pins, kWireless, true) == SystemCallError::kSuccess,
          "the wireless card could not be turned on");
    check(drive(pins, kWireless, false) == SystemCallError::kAccessDenied,
          "the wireless card could be turned off");
    check(drive(pins, kCardReader, true) == SystemCallError::kAccessDenied,
          "a pin that is not to be driven was");
  }

  constexpr time_t kSet = 1'577'836'800; // 2020-01-01
  check(time(nullptr) > kSet, "the time was not set");
  return failures;
}
