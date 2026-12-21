/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/systemcall.h>
#include <base/timer.h>
#include <chrono>
#include <cstdint>
#include <optional>
#include <power.capnp.h>
#include <power.rpc.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

// Holding the machine and the screen awake (Power.hold). See
// services/power.md#holding-the-machine-awake. That a hold keeps the machine from sleeping when
// idle is useIdleSleep's to check, on the one machine that sleeps.
namespace desktop::holds_test {
namespace {

struct Listed {
  ::HoldKind kind = ::HoldKind::MACHINE;
  std::string application;
  bool inEffect = false;
};

// Every hold whose reason is `reason`, as Power.holders lists them.
base::Async<std::vector<Listed>> listed(rpc::PowerStatus::Client &status, std::string_view reason) {
  std::vector<Listed> found;
  auto answer = co_await status.holdersRequest().send();
  if (!answer.ok()) {
    co_return found;
  }
  for (auto holder : answer.results().getHolders()) {
    if (std::string_view(holder.getReason().cStr()) == reason) {
      found.push_back({holder.getKind(), holder.getApplication().cStr(), holder.getInEffect()});
    }
  }
  co_return found;
}

// Waits up to five seconds for the holds with `reason` to be as `wanted` says. True if they came
// to be.
template <typename Wanted>
base::Async<bool> until(base::Executor &executor, rpc::PowerStatus::Client &status,
                        std::string_view reason, Wanted wanted) {
  auto timer = base::Timer::create();
  for (int attempt = 0; attempt < 100; ++attempt) {
    if (wanted(co_await listed(status, reason))) {
      co_return true;
    }
    timer.setAfter(std::chrono::microseconds(50'000));
    co_await base::Awaitable(executor, timer.handle());
  }
  co_return false;
}

// This process's band, as the process list gives it.
ProcessBand ownBand() {
  ObjectInfo info;
  ProcessListEntry entry = {};
  size_t reported = 1;
  if ((base::objectInfo(kCurrentProcess, &info) != SystemCallError::kSuccess) ||
      (base::processList(info.id, &entry, &reported) != SystemCallError::kSuccess) || !reported ||
      (entry.id != info.id)) {
    return ProcessBand::kNone;
  }
  return static_cast<ProcessBand>(entry.band);
}

// Waits up to ten seconds for this process to be ranked in use, or not: longer than Audio keeps a
// program it heard ranked. True if it came to be.
base::Async<bool> rankedInUse(base::Executor &executor, bool wanted) {
  auto timer = base::Timer::create();
  for (int attempt = 0; attempt < 200; ++attempt) {
    if ((ownBand() >= ProcessBand::kVisible) == wanted) {
      co_return true;
    }
    timer.setAfter(std::chrono::microseconds(50'000));
    co_await base::Awaitable(executor, timer.handle());
  }
  co_return false;
}

template <typename Client>
base::Async<std::pair<SystemCallError, base::Event>> take(Client &client, ::HoldKind kind,
                                                          std::string_view reason) {
  auto request = client.holdRequest();
  request.setKind(kind);
  request.setReason(capnp::Text::Reader(reason.data(), reason.size()));
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return std::pair{answer.status(), base::Event()};
  }
  co_return std::pair{SystemCallError::kSuccess, answer.handles.hold.take()};
}

template <typename Client>
base::Async<std::optional<std::pair<std::unique_ptr<base::rpc::Client>, std::unique_ptr<Client>>>>
reach(base::Executor &executor, const char *name, uint64_t interface) {
  auto opened = co_await base::openService(executor, name);
  if (!opened.ok()) {
    base::logError("Holds: opening \"%s\" failed with %ld.", name,
                   static_cast<long>(opened.status()));
    co_return std::nullopt;
  }
  auto transport =
      std::make_unique<base::rpc::Client>(executor, opened.handles.service.take(), interface);
  auto client = std::make_unique<Client>(*transport);
  transport->start();
  co_return std::pair{std::move(transport), std::move(client)};
}

base::Task exercise(base::Executor &executor, int &failures) {
  auto check = [&failures](bool okay, const char *what) {
    if (!okay) {
      base::logError("Holds: %s.", what);
      ++failures;
    }
  };

  auto power = co_await reach<rpc::Power::Client>(executor, "power", rpc::Power::kInterfaceId);
  auto status = co_await reach<rpc::PowerStatus::Client>(executor, "power.status",
                                                         rpc::PowerStatus::kInterfaceId);
  auto holding =
      co_await reach<rpc::PowerHold::Client>(executor, "power.hold", rpc::PowerHold::kInterfaceId);
  auto windows =
      co_await reach<rpc::Compositor::Client>(executor, "windows", rpc::Compositor::kInterfaceId);
  if (!power || !status || !holding || !windows) {
    ++failures;
    executor.stop();
    co_return;
  }
  auto &statusClient = *status->second;
  auto &holder = *holding->second;

  // A hold on the machine is listed, in effect, under this program's name, until it is closed.
  constexpr std::string_view kMachine = "testing a machine hold";
  auto machine = co_await take(*power->second, ::HoldKind::MACHINE, kMachine);
  check(machine.first == SystemCallError::kSuccess && machine.second.valid(),
        "Power.hold did not hold the machine");
  auto found = co_await listed(statusClient, kMachine);
  check(found.size() == 1 && found[0].kind == ::HoldKind::MACHINE && found[0].inEffect &&
            std::string_view(found[0].application).ends_with("TestSuite"),
        "the machine hold was not listed as this program's, in effect");

  // A program holding the machine awake is in use (processSetBand).
  check(co_await rankedInUse(executor, true),
        "holding the machine did not rank this program in use");

  // Reasons are checked.
  check((co_await take(holder, ::HoldKind::MACHINE, "")).first == SystemCallError::kInvalid,
        "an empty reason was not refused");
  check((co_await take(holder, ::HoldKind::MACHINE, std::string(161, 'a'))).first ==
            SystemCallError::kInvalid,
        "a reason too long was not refused");
  check((co_await take(holder, ::HoldKind::MACHINE, "\xff")).first ==
            SystemCallError::kIllegalSequence,
        "a reason that is not UTF-8 was not refused");
  check((co_await take(holder, static_cast<::HoldKind>(7), "testing")).first ==
            SystemCallError::kInvalid,
        "an unknown kind was not refused");

  // A program has 16 at once, counted across its connections, and closing them releases them.
  constexpr std::string_view kMany = "testing the limit";
  std::vector<base::Event> many;
  for (int index = 1; index < 16; ++index) {
    auto taken = co_await take(holder, ::HoldKind::MACHINE, kMany);
    check(taken.first == SystemCallError::kSuccess, "a hold within the limit was refused");
    many.push_back(std::move(taken.second));
  }
  check((co_await take(holder, ::HoldKind::MACHINE, kMany)).first == SystemCallError::kNoMemory,
        "a hold past the limit was not refused");
  many.clear();
  check(co_await until(executor, statusClient, kMany,
                       [](const std::vector<Listed> &found) { return found.empty(); }),
        "closing holds did not release them");

  // A display hold applies while this program shows a window. The suite may show one already;
  // the window made here shows in the workspace shown, so the hold applies once it opens, and
  // stops applying when it closes if no other window of the suite shows.
  constexpr std::string_view kDisplay = "testing a display hold";
  auto display = co_await take(holder, ::HoldKind::DISPLAY, kDisplay);
  check(display.first == SystemCallError::kSuccess, "PowerHold.hold did not hold the display");
  auto before = co_await listed(statusClient, kDisplay);
  check(before.size() == 1 && before[0].kind == ::HoldKind::DISPLAY,
        "the display hold was not listed");
  auto shownBefore = !before.empty() && before[0].inEffect;

  auto request = windows->second->createWindowRequest();
  request.setTitle("Holding the display");
  auto made = co_await request.send();
  check(made.ok(), "the window holding the display could not be made");
  base::Channel window = made.ok() ? made.handles.window.take() : base::Channel();
  check(co_await until(executor, statusClient, kDisplay,
                       [](const std::vector<Listed> &found) {
                         return found.size() == 1 && found[0].inEffect;
                       }),
        "the display hold did not apply once a window showed");

  window = {};
  if (shownBefore) {
    base::logInfo("Holds: another window of the suite shows, so closing this one changes "
                  "nothing; not checked.");
  } else {
    check(co_await until(executor, statusClient, kDisplay,
                         [](const std::vector<Listed> &found) {
                           return found.size() == 1 && !found[0].inEffect;
                         }),
          "the display hold still applied once its window closed");
  }

  display.second = {};
  machine.second = {};
  check(co_await until(executor, statusClient, kDisplay,
                       [](const std::vector<Listed> &found) { return found.empty(); }) &&
            (co_await listed(statusClient, kMachine)).empty(),
        "closing the last holds did not release them");
  if (!shownBefore) {
    check(co_await rankedInUse(executor, false),
          "this program was still ranked in use once its holds and window were gone");
  }
  executor.stop();
}
} // namespace
} // namespace desktop::holds_test

int usePowerHolds() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  auto failures = 0;
  executor.spawn(desktop::holds_test::exercise(executor, failures));
  executor.run();
  return failures;
}
