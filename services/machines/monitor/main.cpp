/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The monitor of a Linux guest
 *   Desktop Machines Service
 **********************************************************/
#include "../machines.h"
#include "machine.h"
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/system/handle.h>
#include <base/timer.h>
#include <chrono>
#include <machines.rpc.h>
#include <memory>
#include <time.h>

// Runs one guest for the Machines service, which starts it with a channel to ask on: the guest and
// what to start in it, then each session to pass to the guest's agent, and whether to end. See
// services/machines.md.
namespace desktop::machines::monitor {
namespace {

// How long the guest runs with no session before it ends, and how often that is looked at.
constexpr auto kIdle = std::chrono::minutes(5);
constexpr auto kIdleCheck = std::chrono::seconds(30);

uint64_t monotonic() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000000 + static_cast<uint64_t>(time.tv_nsec);
}

class Monitor {
public:
  Monitor(base::Executor &executor, base::rpc::Client &transport)
      : executor_(executor), host_(transport) {}

  base::Task run() {
    ProcessHandle payer;
    if (base::handleDuplicate(kCurrentProcess, ProcessRights::kCharge | ProcessRights::kTransfer,
                              &payer) != SystemCallError::kSuccess) {
      base::logError("The monitor could not name itself as the guest's payer.");
      Machine::stop(1);
    }
    auto request = host_.startRequest();
    request.handles.payer = base::Process(payer);
    auto answer = co_await request.send();
    if (!answer.ok() ||
        (static_cast<SystemCallError>(answer.results().getStatus()) != SystemCallError::kSuccess)) {
      // The service knows why, and says so to whoever asked for the guest.
      Machine::stop(1);
    }
    auto results = answer.results();
    Configuration configuration;
    configuration.guest = GuestHandle(static_cast<uint64_t>(answer.handles.guest.release()));
    configuration.memory = answer.handles.memory.release();
    configuration.kernel = answer.handles.kernel.release();
    configuration.kernelSize = results.getKernelSize();
    configuration.image = answer.handles.image.release();
    configuration.imageSize = results.getImageSize();
    configuration.processors = results.getProcessors();
    configuration.bytes = results.getBytes();
    machine_ = std::make_unique<Machine>(configuration);
    if (!machine_->start()) {
      Machine::stop(1);
    }

    executor_.spawn(idle());
    for (;;) {
      auto next = host_.nextRequest();
      auto given = co_await next.send();
      if (!given.ok()) {
        // The service has gone, and with it every caller.
        Machine::stop(0);
      }
      ++received_;
      machine_->sockets().add(given.handles.session.release());
    }
  }

private:
  base::Task idle() {
    auto timer = base::Timer::create();
    for (;;) {
      timer.setAfter(kIdleCheck);
      co_await base::Awaitable(executor_, timer.handle());
      auto &sockets = machine_->sockets();
      if (sockets.sessions() ||
          (monotonic() - sockets.idleSince() < std::chrono::nanoseconds(kIdle).count())) {
        continue;
      }
      auto request = host_.stopRequest();
      request.setReceived(received_);
      auto answer = co_await request.send();
      if (answer.ok() && answer.results().getGranted()) {
        base::logInfo("Linux stopped, having run no command for %lld minutes.",
                      static_cast<long long>(kIdle.count()));
        Machine::stop(0);
      }
    }
  }

  base::Executor &executor_;
  rpc::MachineHost::Client host_;
  std::unique_ptr<Machine> machine_;
  uint64_t received_ = 0;
};
} // namespace
} // namespace desktop::machines::monitor

int main(int, char *[]) {
  using namespace desktop;
  auto channel = base::takeStartupHandle(machines::kHostStartupHandle);
  if (!channel.isValid()) {
    base::logError("The monitor is started by the Machines service.");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    base::logError("Could not create an executor.");
    return 1;
  }
  try {
    base::rpc::Client transport(executor,
                                base::Channel(ChannelHandle(static_cast<uint64_t>(channel))),
                                rpc::MachineHost::kInterfaceId);
    transport.start();
    machines::monitor::Monitor monitor(executor, transport);
    executor.spawn(monitor.run());
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The monitor stopped: %s.", thrown.what());
  }
  return 1;
}
