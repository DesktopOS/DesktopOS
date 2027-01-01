/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system management controller of a Mac
 *   Desktop Drivers
 **********************************************************/
#include "../sensors/sensors.h"
#include "controller.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <base/log.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
#include <exception>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

// The services of a Mac's SMC: the machine's firmware, as the system asks for it, and its sensors.
// See drivers/README.md#a-macs-smc.
namespace desktop::apple_smc {
// What has happened, which every caller hears of: how many events there were and the latest.
struct Events {
  explicit Events(base::Executor &executor) : waiters(executor) {}

  void add(Notice notice) {
    latest = (notice == Notice::kPowerButton) ? ::Event::POWER_BUTTON
             : (notice == Notice::kLid)       ? ::Event::LID_CHANGED
                                              : ::Event::BATTERY_CHANGED;
    ++count;
    waiters.notify();
  }

  base::Waiters waiters;

  // Not zero before the first, so that a caller's first question is answered at once and it reads
  // how the lid is before that changes.
  uint64_t count = 1;
  ::Event latest = ::Event::NONE;
};

// The interface of the machine's firmware (services/acpi/acpi.capnp), of which it has what stops
// the machine, its battery, its charger and its lid. What it says of sleep is that there is none.
class Firmware : public rpc::Acpi::Service {
public:
  Firmware(Controller &controller, Events &events) : controller_(controller), events_(events) {}

  base::rpc::Handled powerOff(PowerOffContext context) override {
    base::logInfo("Turning the machine off.");
    base::logSync();
    (void)co_await controller_.turnOff();
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  // Fails once the power chip has been told, since what restarts a Mac is the kernel's: its
  // watchdog.
  base::rpc::Handled reset(ResetContext context) override {
    (void)co_await controller_.expectRestart();
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    auto seen = context.params().getSeen();
    while (events_.count == seen) {
      co_await events_.waiters;
    }
    context.results().setCount(events_.count);
    context.results().setEvent(events_.latest);
    context.reply();
    co_return;
  }

  base::rpc::Handled batteries(BatteriesContext context) override {
    BatteryKeys keys;
    keys.percent = co_await controller_.number(letters("BUIC"));
    keys.remaining = co_await controller_.number(letters("B0RM"));
    keys.full = co_await controller_.number(letters("B0FC"));
    keys.design = co_await controller_.number(letters("B0DC"));
    keys.millivolts = co_await controller_.number(letters("B0AV"));
    keys.milliamps = co_await controller_.number(letters("B0AC"));
    keys.cycles = co_await controller_.number(letters("B0CT"));
    keys.untilEmpty = co_await controller_.number(letters("B0TE"));
    keys.untilFull = co_await controller_.number(letters("B0TF"));
    keys.almostEmpty = co_await controller_.number(letters("BCF0"));

    if (auto battery = batteryFrom(keys)) {
      auto into = context.results().initBatteries(1)[0];
      into.setPath(controller_.name().c_str());
      into.setInstalled(true);
      into.setDischarging(battery->discharging);
      into.setCharging(battery->charging);
      into.setCritical(battery->critical);
      into.setRemaining(battery->remaining);
      into.setLastFull(battery->lastFull);
      into.setDesignCapacity(battery->designCapacity);
      into.setPercent(battery->percent);
      into.setRate(battery->rate);
      into.setSeconds(battery->seconds);
      into.setVoltage(battery->voltage);
      into.setCycles(battery->cycles);
    }
    context.reply();
    co_return;
  }

  // Which charger is in use is not zero while there is one.
  base::rpc::Handled acAdapter(AcAdapterContext context) override {
    auto charger = co_await controller_.number(letters("CHIS"));
    context.results().setPresent(charger.has_value());
    context.results().setOnline(charger.value_or(0) != 0);
    context.reply();
    co_return;
  }

  base::rpc::Handled lid(LidContext context) override {
    auto shut = co_await controller_.number(letters("MSLD"));
    context.results().setPresent(shut.has_value());
    context.results().setOpen(!shut.value_or(0));
    context.reply();
    co_return;
  }
  base::rpc::Handled wirelessButton(WirelessButtonContext context) override {
    context.reply();
    co_return;
  }
  base::rpc::Handled sleepState(SleepStateContext context) override {
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  Events &events_;
};

// The pins the devicetree describes the SMC as having, by which it switches the power of other
// devices. One may be turned on here, the wireless card's; any other is left as it is.
class Pins : public rpc::Gpio::Service {
public:
  explicit Pins(Controller &controller) : controller_(controller) {}

  base::rpc::Handled claim(ClaimContext context) override { co_return refuse(context); }
  base::rpc::Handled acknowledge(AcknowledgeContext context) override { co_return refuse(context); }
  base::rpc::Handled read(ReadContext context) override { co_return refuse(context); }
  base::rpc::Handled select(SelectContext context) override { co_return refuse(context); }

  base::rpc::Handled drive(DriveContext context) override {
    constexpr uint16_t kWireless = 0x0d;
    if ((context.params().getPin() != kWireless) || !context.params().getHigh()) {
      context.fail(SystemCallError::kAccessDenied);
    } else if (co_await controller_.turnOnWireless()) {
      base::logInfo("Turned on the wireless card.");
      context.reply();
    } else {
      context.fail(SystemCallError::kNotReady);
    }
  }

private:
  template <typename Context> static void refuse(Context &context) {
    context.fail(SystemCallError::kAccessDenied);
  }

  Controller &controller_;
};

// What the devicetree says there is to measure, as it stands.
base::Async<sensors::Report> measure(Controller &controller) {
  sensors::Report report{.device = "System board", .readings = {}};
  for (const auto &sensor : controller.sensors()) {
    auto value = co_await controller.read(sensor.key);
    auto amount = value ? thousandths(*value) : std::nullopt;
    if (!amount) {
      continue;
    }
    sensors::Reading reading{.name = sensor.name, .value = *amount};
    switch (sensor.kind) {
    case Sensor::Kind::kTemperature:
      reading.kind = ::SensorKind::TEMPERATURE;
      break;
    case Sensor::Kind::kPower:
      reading.kind = ::SensorKind::POWER;
      break;
    case Sensor::Kind::kFan:
      reading.kind = ::SensorKind::FAN;
      reading.value /= 1000;
      if (auto highest = sensor.highest ? co_await controller.read(sensor.highest) : std::nullopt) {
        if (auto speed = thousandths(*highest)) {
          reading.high = *speed / 1000;
        }
      }
      break;
    }
    report.readings.push_back(std::move(reading));
  }
  co_return report;
}

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller), events_(executor),
        sensors_(executor, [this] { return measure(controller_); }), pins_(controller) {
    controller_.onNotice([this](Notice notice) { events_.add(notice); });
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (context.params().getClass() == "sensors") {
      sensors_.serve(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    if (context.params().getClass() == "gpio") {
      pinCallers_.push_back(std::make_unique<rpc::Gpio::Server>(
          executor_, context.paramHandles.client.take(), pins_));
      pinCallers_.back()->start();
      context.reply();
      co_return;
    }
    auto caller = std::make_unique<Caller>(executor_, controller_, events_,
                                           context.paramHandles.client.take());
    caller->server.start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

private:
  struct Caller {
    Caller(base::Executor &executor, Controller &controller, Events &events, base::Channel client)
        : firmware(controller, events), server(executor, std::move(client), firmware) {}
    Firmware firmware;
    rpc::Acpi::Server server;
  };

  base::Executor &executor_;
  Controller &controller_;
  Events events_;
  sensors::Provider sensors_;
  Pins pins_;
  std::vector<std::unique_ptr<Caller>> callers_;
  std::vector<std::unique_ptr<rpc::Gpio::Server>> pinCallers_;
};

class AppleSmc : public rpc::DriverProvider::Service {
public:
  explicit AppleSmc(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    base::Channel told = context.paramHandles.manager.take();
    auto windows = description.getRegisters();
    if (!context.paramHandles.transport.valid() || !told.valid() || (windows.size() < 2)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    base::rpc::Client managerTransport(executor_, std::move(told),
                                       rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(managerTransport);
    managerTransport.start();

    // Kept whether or not it starts, since a coprocessor that was woken has a task referring to it.
    controllers_.push_back(std::make_unique<Bound>(executor_, description.getName().cStr(),
                                                   context.paramHandles.transport.take()));
    auto &bound = *controllers_.back();
    const char *reason = nullptr;
    auto started = false;
    try {
      started = co_await bound.controller.start(manager, windows[1].getAddress(), reason);
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", bound.controller.name().c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!started) {
      base::logError("Could not start %s: %s.", bound.controller.name().c_str(), reason);
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    bound.provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   bound.callers);
    bound.provider->start();
    base::logInfo("Took %s: Apple SMC.", bound.controller.name().c_str());
    auto measures = !bound.controller.sensors().empty();
    auto presents = context.results().initPresents(measures ? 2 : 1);
    presents.set(0, "gpio");
    if (measures) {
      presents.set(1, "sensors");
    }
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  struct Bound {
    Bound(base::Executor &executor, std::string name, base::Channel transport)
        : controller(executor, std::move(name), std::move(transport)),
          callers(executor, controller) {}
    Controller controller;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Executor &executor_;
  std::vector<std::unique_ptr<Bound>> controllers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleSmc &driver) : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  AppleSmc &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_smc

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::apple_smc::AppleSmc driver(executor);
  desktop::apple_smc::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
