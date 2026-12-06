/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Serving a device's sensors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <sensors.capnp.h>
#include <sensors.rpc.h>
#include <string>
#include <utility>
#include <vector>

// The driver's side of the `sensors` class. See drivers/sensors.md.
namespace desktop::sensors {

// One figure, as SensorReading in drivers/sensors.capnp describes it.
struct Reading {
  std::string name;
  ::SensorKind kind = ::SensorKind::TEMPERATURE;
  int64_t value = 0;
  std::string text;
  std::optional<int64_t> high;
  std::optional<int64_t> critical;
};

// What the device is called, and what it measures now.
struct Report {
  std::string device;
  std::vector<Reading> readings;
};

// Answers every caller of one device through `read`, which runs on the executor, once for each call
// and not only one at a time.
class Provider : public rpc::Sensors::Service {
public:
  using Read = std::function<base::Async<Report>()>;

  Provider(base::Executor &executor, Read read) : executor_(executor), read_(std::move(read)) {}

  // Takes a connection DeviceProvider.connect was given for the class.
  void serve(base::Channel client) {
    // Callers that have gone, with no call still being answered.
    std::erase_if(servers_,
                  [](const auto &server) { return server->finished() && server->idle(); });

    servers_.push_back(std::make_unique<rpc::Sensors::Server>(executor_, std::move(client), *this));
    servers_.back()->start();
  }

  base::rpc::Handled read(ReadContext context) override {
    auto report = co_await read_();

    context.results().setDevice(report.device.c_str());
    auto readings = context.results().initReadings(static_cast<unsigned>(report.readings.size()));
    for (unsigned index = 0; index < readings.size(); ++index) {
      const auto &from = report.readings[index];
      auto into = readings[index];
      into.setName(from.name.c_str());
      into.setKind(from.kind);
      into.setValue(from.value);
      into.setText(from.text.c_str());
      into.setHasHigh(from.high.has_value());
      into.setHigh(from.high.value_or(0));
      into.setHasCritical(from.critical.has_value());
      into.setCritical(from.critical.value_or(0));
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Read read_;
  std::vector<std::unique_ptr<rpc::Sensors::Server>> servers_;
};
} // namespace desktop::sensors
