/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <base/registry.h>
#include <base/rpc/client.h>
#include <memory>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

// The client half of services/power/power.capnp, part of libbase-cpp for the same reason as the
// statistics client: callers want it synchronously, and a separate shared object would add a soname
// and NEEDED entry to small programs.
namespace desktop::power {
namespace {

base::Task reachService(base::Executor &executor, base::Channel &found) {
  auto opened = co_await base::openService(executor, "power");
  if (opened.ok()) {
    found = opened.handles.service.take();
  } else {
    base::logError("Could not reach the power service: %ld.", static_cast<long>(opened.status()));
  }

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
      battery.voltage = reading.getVoltage();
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

// A reply means failure: the machine should have stopped before one could be written.
base::Task stopFrom(base::Executor &executor, rpc::Power::Client &power, const char *reason,
                    bool restarting, bool readyToStop, long &error) {
  if (restarting) {
    auto request = power.restartRequest();
    request.setReason(reason);
    request.setReadyToStop(readyToStop);
    error = static_cast<long>((co_await request.send()).status());
  } else {
    auto request = power.shutdownRequest();
    request.setReason(reason);
    request.setReadyToStop(readyToStop);
    error = static_cast<long>((co_await request.send()).status());
  }

  executor.stop();
}

base::Task suspendFrom(base::Executor &executor, rpc::Power::Client &power, const char *reason,
                       bool force, long &error, Woken &woken) {
  auto request = power.suspendRequest();
  request.setReason(reason);
  request.setForce(force);
  auto answered = co_await request.send();
  error = static_cast<long>(answered.status());
  if (answered.ok()) {
    woken.refused = answered.results().getWoken().getRefused();
    woken.failed = answered.results().getWoken().getFailed();
  }
  executor.stop();
}

// The channel, opened when first needed and kept while the service runs. Opened by an explicit call
// rather than a static constructor, as in the statistics client.
class Connection {
public:
  rpc::Power::Client *client() {
    if (reached_ && !(transport_ && base::connectionLost(*transport_))) {
      return power_.get();
    }

    // Opened again once the power service has ended, which starts it again (see
    // library/loader.md#when-a-service-ends), but not after an open failed. The old client's
    // reader ends when the executor next runs, which the open below does.
    power_.reset();
    transport_.reset();
    reached_ = true;

    if (!base::bootstrapChannel().isValid() || !executor_.valid()) {
      base::logError("No service registry; cannot reach the power service.");
      return nullptr;
    }

    base::Channel found;
    executor_.spawn(reachService(executor_, found));
    executor_.run();
    if (!found.valid()) {
      return nullptr;
    }

    transport_ =
        std::make_unique<base::rpc::Client>(executor_, std::move(found), rpc::Power::kInterfaceId);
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

bool stop(const char *reason, bool restarting, bool readyToStop, long &error) {
  auto *power = connection().client();
  if (!power) {
    error = static_cast<long>(SystemCallError::kNotFound);
    return false;
  }

  auto &executor = connection().executor();
  executor.spawn(stopFrom(executor, *power, reason ? reason : "", restarting, readyToStop, error));
  executor.run();

  // Returning at all means the request failed. The error says which step refused.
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

bool shutdown(const char *reason, long &error, bool readyToStop) {
  return stop(reason, false, readyToStop, error);
}

bool restart(const char *reason, long &error, bool readyToStop) {
  return stop(reason, true, readyToStop, error);
}
bool suspend(const char *reason, long &error, bool force, Woken *woken) {
  auto *power = connection().client();
  if (!power) {
    error = static_cast<long>(SystemCallError::kNotFound);
    return false;
  }

  Woken ignored;
  auto &executor = connection().executor();
  executor.spawn(
      suspendFrom(executor, *power, reason ? reason : "", force, error, woken ? *woken : ignored));
  executor.run();
  return error == static_cast<long>(SystemCallError::kSuccess);
}
} // namespace desktop::power
