/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <network.capnp.h>
#include <network.rpc.h>
#include <settings/registry.h>
#include <string>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <vector>

// Setting the real-time clock: who may, and the network service doing it from the SNTP servers
// tools/run.py serves from the host (see ntp_reply there), which the suite names in the time
// settings. See services/network.md#the-clock.
namespace desktop::clock_test {
namespace {
// QEMU's user-mode network delivers what the guest sends to this address to the host's loopback.
constexpr const char *kHost = "10.0.2.2";

// How far the clock is moved for the service to set it back.
constexpr int64_t kShiftSeconds = 86'400;

// How far a corrected clock may be from the expected time: the host's clock and the guest's
// started from the same source, and the exchange happens on one machine.
constexpr int64_t kToleranceMicroseconds = 5'000'000;

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Clock check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

int64_t now(clockid_t clock) {
  timespec time{};
  clock_gettime(clock, &time);
  return int64_t(time.tv_sec) * 1'000'000 + time.tv_nsec / 1000;
}

// Without the clock right, nothing can set the time, through the system call or the C library.
void unprivileged(Checks &checks) {
  checks.check(base::clockSet(base::systemHandle(), 0) == SystemCallError::kBadFile,
               "clockSet without a System handle did not fail with kBadFile");

  timespec time{};
  clock_gettime(CLOCK_REALTIME, &time);
  checks.check(clock_settime(CLOCK_REALTIME, &time) == -1 && errno == EPERM,
               "clock_settime without the clock right did not fail with EPERM");
  checks.check(clock_settime(CLOCK_MONOTONIC, &time) == -1 && errno == EINVAL,
               "clock_settime on the monotonic clock did not fail with EINVAL");
}

struct Fixture {
  base::Executor &executor;
  Checks &checks;
  std::string good;
  std::string refusing;
  settings::Store &store;
};

base::Async<bool> pause(base::Executor &executor, uint64_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds));
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// Names `servers` in the settings and waits for the service to report them.
base::Async<bool> name(Fixture &fixture, rpc::Network::Client &network,
                       std::vector<std::string> servers) {
  settings::Diagnostic error;
  settings::Value::Array array;
  for (const auto &server : servers) {
    array.emplace_back(server);
  }
  if (!fixture.store.set("servers", settings::Value(std::move(array)), error) ||
      !fixture.store.save(error)) {
    co_return false;
  }

  for (unsigned tries = 0; tries < 100; ++tries) {
    auto answered = co_await network.timeRequest().send();
    if (!answered.ok()) {
      co_return false;
    }
    auto listed = answered.results().getServers();
    auto same = listed.size() == servers.size();
    for (unsigned index = 0; same && index < listed.size(); ++index) {
      same = servers[index] == listed[index].cStr();
    }
    if (same) {
      co_return true;
    }
    (void)co_await pause(fixture.executor, 100'000);
  }
  co_return false;
}

// False if it stopped before the end.
base::Async<bool> exercise(Fixture &fixture, rpc::Network::Client &network,
                           rpc::TestService::Client &testService) {
  auto &checks = fixture.checks;

  // A server that refuses fails the round, and the clock is left alone.
  if (!checks.check(co_await name(fixture, network, {fixture.refusing}),
                    "the refusing server was not applied")) {
    co_return false;
  }
  auto refused = co_await network.synchronizeRequest().send();
  checks.check(refused.status() == SystemCallError::kUnexpected,
               "a refusing server did not fail the round with kUnexpected");

  // The next server is asked when one refuses.
  if (!checks.check(co_await name(fixture, network, {fixture.refusing, fixture.good}),
                    "the fixture servers were not applied")) {
    co_return false;
  }
  auto first = co_await network.synchronizeRequest().send();
  if (!checks.check(first.ok(), "synchronizing with the fixture server failed")) {
    co_return false;
  }
  checks.check(first.results().getLast().getServer() == fixture.good,
               "the clock was not set from the server that answered");
  checks.check(first.results().getLast().getStratum() == 2, "the server's stratum was not kept");

  // Moved a day back, the clock is set forward by a day.
  auto realtime = now(CLOCK_REALTIME);
  auto monotonic = now(CLOCK_MONOTONIC);
  auto shiftRequest = testService.shiftClockRequest();
  shiftRequest.setSeconds(-kShiftSeconds);
  auto shifted = co_await shiftRequest.send();
  if (!checks.check(shifted.ok() && shifted.results().getStatus() == 0,
                    "the test service could not move the clock")) {
    co_return false;
  }
  checks.check(now(CLOCK_REALTIME) < realtime - (kShiftSeconds - 60) * 1'000'000,
               "moving the clock back did not move CLOCK_REALTIME");

  auto second = co_await network.synchronizeRequest().send();
  if (checks.check(second.ok(), "synchronizing after moving the clock failed")) {
    auto offset = second.results().getLast().getOffsetMicroseconds();
    checks.check(std::abs(offset - kShiftSeconds * 1'000'000) < kToleranceMicroseconds,
                 "the offset was not the day the clock was moved");
  }
  auto expected = realtime + (now(CLOCK_MONOTONIC) - monotonic);
  checks.check(std::abs(now(CLOCK_REALTIME) - expected) < kToleranceMicroseconds,
               "the clock was not set back to the right time");

  auto status = co_await network.timeRequest().send();
  checks.check(status.ok() && status.results().getEnabled() && status.results().getSynchronized() &&
                   status.results().getLast().getServer() == fixture.good,
               "Network.time does not report the exchange that set the clock");
  co_return true;
}

void fixture(Checks &checks, const std::string &good, const std::string &refusing) {
  base::Executor executor;
  if (!checks.check(executor.valid(), "no executor")) {
    return;
  }

  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.time", error);
  if (!checks.check(store != nullptr, "the time settings could not be opened")) {
    return;
  }

  Fixture state{executor, checks, std::string(kHost) + ":" + good,
                std::string(kHost) + ":" + refusing, *store};
  auto finished = false;
  auto run = [&]() -> base::Task {
    auto network = co_await base::openService(executor, "network");
    auto testService = co_await base::openService(executor, "testservice");
    if (checks.check(network.ok() && testService.ok(), "a service could not be opened")) {
      base::Channel networkChannel = network.handles.service.take();
      base::rpc::Client networkTransport(executor, std::move(networkChannel),
                                         rpc::Network::kInterfaceId);
      rpc::Network::Client networkClient(networkTransport);
      base::Channel testChannel = testService.handles.service.take();
      base::rpc::Client testTransport(executor, std::move(testChannel),
                                      rpc::TestService::kInterfaceId);
      rpc::TestService::Client testClient(testTransport);
      networkTransport.start();
      testTransport.start();

      (void)co_await exercise(state, networkClient, testClient);

      // Back to the defaults, which persist in the volume otherwise.
      checks.check(store->reset("servers", error) && store->save(error),
                   "the time settings could not be reset");
      testTransport.stop();
      networkTransport.stop();
    }
    finished = true;
    executor.stop();
  };

  // Bounds a lost reply; the rounds themselves take two seconds at most per server here, but a
  // synchronization first waits for any round already asking the default servers.
  auto watchdog = [&]() -> base::Task {
    (void)co_await pause(executor, 90'000'000);
    executor.stop();
  };

  executor.spawn(watchdog());
  executor.spawn(run());
  executor.run();
  executor.drain();
  checks.check(finished, "timed out");
}
} // namespace
} // namespace desktop::clock_test

int useClock() {
  using namespace desktop::clock_test;
  Checks checks;
  unprivileged(checks);

  // Only runs with a network attached, which is when tools/run.py starts the servers and names
  // their ports.
  auto good = desktop::base::commandLineOption("netntp");
  auto refusing = desktop::base::commandLineOption("netntprefuse");
  if (good && !good->empty() && refusing && !refusing->empty()) {
    fixture(checks, *good, *refusing);
  } else if (desktop::base::commandLineOption("nettest") == "required") {
    checks.check(false, "the run attached a network but named no time server");
  }
  return checks.failures;
}
