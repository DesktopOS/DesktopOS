/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Power client
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/power.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <memory>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

// The client half of services/power/power.capnp. Here rather than in a library of its own for the
// reason the statistics client is: a program that wants this wants it synchronously, and a shared
// object would mean a soname and a NEEDED in a program that is one screen of code.
namespace desktop::power {
namespace {

base::Task reachService(base::Executor &executor, ChannelHandle bootstrap, ChannelHandle &found) {
  base::rpc::Client registryTransport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto request = registry.openRequest();
  request.setName("power");

  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.service;
  } else {
    base::logError("Could not reach the power service: %ld.", static_cast<long>(opened.status()));
  }

  registryTransport.stop();
  executor.stop();
}

base::Task readStatusFrom(base::Executor &executor, rpc::Power::Client &power, Status &into,
                          bool &ok) {
  auto answer = co_await power.statusRequest().send();
  if (answer.ok()) {
    into.acPresent = answer.results().getAcPresent();
    into.acOnline = answer.results().getAcOnline();

    for (auto reading : answer.results().getBatteries()) {
      Battery battery;
      battery.path = reading.getPath().cStr();
      battery.model = reading.getModel().cStr();
      battery.serial = reading.getSerial().cStr();
      battery.remaining = reading.getRemaining();
      battery.lastFull = reading.getLastFull();
      battery.designCapacity = reading.getDesignCapacity();
      battery.rate = reading.getRate();
      battery.seconds = reading.getSeconds();
      battery.percent = reading.getPercent();
      battery.installed = reading.getInstalled();
      battery.milliwattHours = reading.getMilliwattHours();
      battery.discharging = reading.getDischarging();
      battery.charging = reading.getCharging();
      battery.critical = reading.getCritical();
      into.batteries.push_back(std::move(battery));
    }

    ok = true;
  } else {
    base::logError("Reading the machine's power failed with %ld.",
                   static_cast<long>(answer.status()));
  }

  executor.stop();
}

// A reply here is a failure: the machine was supposed to be gone before one could be written.
base::Task stopFrom(base::Executor &executor, rpc::Power::Client &power, const char *reason,
                    bool restarting, long &error) {
  if (restarting) {
    auto request = power.restartRequest();
    request.setReason(reason);
    error = static_cast<long>((co_await request.send()).status());
  } else {
    auto request = power.shutdownRequest();
    request.setReason(reason);
    error = static_cast<long>((co_await request.send()).status());
  }

  executor.stop();
}

// The channel, opened once and kept. Built from an explicit call rather than a static constructor,
// for the reason the statistics client gives.
class Connection {
public:
  rpc::Power::Client *client() {
    if (reached_) {
      return power_.get();
    }
    reached_ = true;

    auto bootstrap = base::bootstrapChannel();
    if (!bootstrap.isValid() || !executor_.valid()) {
      base::logError("No service registry, so nothing to ask about the machine's power.");
      return nullptr;
    }

    ChannelHandle found;
    executor_.spawn(reachService(executor_, bootstrap, found));
    executor_.run();
    if (!found.isValid()) {
      return nullptr;
    }

    transport_ = std::make_unique<base::rpc::Client>(executor_, found, rpc::Power::kInterfaceId);
    transport_->start();
    power_ = std::make_unique<rpc::Power::Client>(*transport_);
    return power_.get();
  }

  base::Executor &executor() { return executor_; }

private:
  base::Executor executor_;
  bool reached_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Power::Client> power_;
};

Connection &connection() {
  static Connection instance;
  return instance;
}

bool stop(const char *reason, bool restarting, long &error) {
  auto *power = connection().client();
  if (!power) {
    error = static_cast<long>(SystemCallError::kNotFound);
    return false;
  }

  auto &executor = connection().executor();
  executor.spawn(stopFrom(executor, *power, reason ? reason : "", restarting, error));
  executor.run();

  // Reaching this line at all is the failure. What is returned is false in every case; the error is
  // what says which step refused.
  return false;
}
} // namespace

bool readStatus(Status &into) {
  auto *power = connection().client();
  if (!power) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readStatusFrom(executor, *power, into, ok));
  executor.run();
  return ok;
}

bool shutdown(const char *reason, long &error) { return stop(reason, false, error); }

bool restart(const char *reason, long &error) { return stop(reason, true, error); }
} // namespace desktop::power
