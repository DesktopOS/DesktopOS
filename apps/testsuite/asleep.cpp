/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows without their programs
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/object.h>
#include <chrono>
#include <crashreporter.rpc.h>
#include <optional>
#include <signal.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

// The windows of a program that crashes, as Compositor.asleep lists them, and the program coming
// back to one. See services/restore.md.
namespace desktop {
int crashWindowChild(std::string_view again);
int testCrashedWindows();

namespace {

constexpr auto kTimeout = std::chrono::seconds(20);
constexpr const char *kRestoreId = "crashing";
constexpr const char *kKept = "Kept window";
constexpr const char *kPassing = "Passing window";
constexpr const char *kBack = "Kept window again";

int report(const char *what) {
  base::logError("Crashed windows: %s.", what);
  return 1;
}

base::Task openAndCrash(base::Executor &executor, window::Window &kept, window::Window &passing,
                        bool again) {
  window::Restore restore;
  restore.id = kRestoreId;
  auto ready = co_await kept.open(again ? kBack : kKept, window::Role::kTiled,
                                  window::Presentation::kNormal, 0, {}, again ? kRestoreId : "") &&
               co_await kept.setRestore(restore);
  if (ready && !again) {
    ready = co_await passing.open(kPassing) && co_await passing.forgetRestore();
  }
  if (ready) {
    int *volatile nowhere = nullptr;
    *nowhere = 1;
  }
  executor.stop();
}

struct Sleeping {
  uint32_t window = 0;
  std::string title;
  std::string id;
  bool recorded = false;
  bool waits = false;
  ::SleepReason why = ::SleepReason::RESTARTED;
  uint64_t crash = 0;
};

// The window asleep under the test's id once its program crashed other than as `last`, or nothing
// if it does not fall asleep.
std::optional<Sleeping> sleeping(rpc::Compositor::Client &compositor, uint64_t last) {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto listed = compositor.asleepRequest().send().wait();
    if (!listed.ok()) {
      return std::nullopt;
    }
    for (auto each : listed.results().getWindows()) {
      if ((std::string_view(each.getId().cStr()) == kRestoreId) && (each.getCrash() != last)) {
        return Sleeping{each.getWindow(),   each.getTitle().cStr(), each.getId().cStr(),
                        each.getRecorded(), each.getWaits(),        each.getWhy(),
                        each.getCrash()};
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return std::nullopt;
}

// Whether the compositor comes to have `wanted` windows with `title`.
bool has(rpc::Compositor::Client &compositor, int wanted, std::string_view title) {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto listed = compositor.windowsRequest().send().wait();
    if (!listed.ok()) {
      return false;
    }
    int count = 0;
    for (auto each : listed.results().getWindows()) {
      count += std::string_view(each.getTitle().cStr()) == title;
    }
    if (count == wanted) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

// Whether `window` has the keyboard focus.
bool focused(rpc::Compositor::Client &compositor, uint32_t window) {
  auto listed = compositor.windowsRequest().send().wait();
  if (!listed.ok()) {
    return false;
  }
  for (auto each : listed.results().getWindows()) {
    if (each.getIdentifier() == window) {
      return each.getFocused();
    }
  }
  return false;
}

// Whether the crash reporter gave the crash of `process` the number `crash`.
bool isCrashOf(rpc::CrashReporter::Client &reporter, uint64_t crash, ProcessHandle process) {
  ObjectInfo info{};
  base::objectInfo(process, &info);
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto recent = reporter.recentRequest().send().wait();
    if (!recent.ok()) {
      return false;
    }
    for (auto each : recent.results().getCrashes()) {
      if (each.getIdentifier() == crash) {
        return each.getProcessId() == info.id;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}
} // namespace

// Opens a window that comes back and one that does not, or with `again` comes back to the first,
// and faults.
int crashWindowChild(std::string_view again) {
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  window::Window kept(executor);
  window::Window passing(executor);
  executor.spawn(openAndCrash(executor, kept, passing, again == "again"));
  executor.run();
  return 1;
}

int testCrashedWindows() {
  auto windows = base::openService("windows");
  auto crashes = base::openService("crashreporter");
  if (!windows.ok() || !crashes.ok()) {
    return report("the compositor or the crash reporter could not be opened");
  }
  base::rpc::Client windowsTransport(windows.handles.service.take(), rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(windowsTransport);
  base::rpc::Client crashesTransport(crashes.handles.service.take(),
                                     rpc::CrashReporter::kInterfaceId);
  rpc::CrashReporter::Client reporter(crashesTransport);

  int failures = 0;
  auto refused = compositor.programCrashedRequest();
  refused.setSession(1);
  if (refused.send().wait().status() != SystemCallError::kAccessDenied) {
    failures += report("any program may say that another crashed");
  }

  // The window that comes back stays, saying so, and the other goes.
  std::optional<Sleeping> first;
  failures += runTestSuiteChild(
      "--crash-window=", signalledExitCode(SIGSEGV), {.opened = true},
      [&](LaunchedChild &launched) {
        first = sleeping(compositor, 0);
        if (!first) {
          return report("the window of a program that crashed did not fall asleep");
        }
        // Whether it waits depends on whether it was on screen, which what else is open decides.
        if ((first->title != kKept) || !first->recorded || (first->why != ::SleepReason::CRASHED)) {
          base::logError("  \"%s\", recorded %d, why %d.", first->title.c_str(), first->recorded,
                         static_cast<int>(first->why));
          return report("the window of a program that crashed is listed wrongly");
        }
        if (!isCrashOf(reporter, first->crash, launched.process)) {
          return report("the window names another crash");
        }
        return 0;
      });
  if (!first) {
    return failures;
  }
  if (!has(compositor, 0, kPassing) || !has(compositor, 1, kKept)) {
    failures += report("the wrong windows of a program that crashed stayed");
  }

  // The program comes back to the same window, and crashes again soon enough that it waits whether
  // or not it is on screen.
  std::optional<Sleeping> second;
  failures += runTestSuiteChild(
      "--crash-window=again", signalledExitCode(SIGSEGV), {.opened = true}, [&](LaunchedChild &) {
        second = sleeping(compositor, first->crash);
        return second ? 0 : report("the window did not fall asleep again");
      });
  if (!second) {
    return failures;
  }
  if ((second->window != first->window) || (second->title != kBack) || !second->waits ||
      !has(compositor, 0, kKept) || !has(compositor, 1, kBack)) {
    failures += report("the program did not come back to its window");
  }

  // It keeps the focus through a lock, with no program and, as no Shell runs, nothing drawing it.
  if (!focused(compositor, second->window)) {
    failures += report("the window does not have the focus");
  }
  if (!compositor.lockRequest().send().wait().ok() ||
      !compositor.unlockRequest().send().wait().ok() || !focused(compositor, second->window)) {
    failures += report("unlocking the session did not give the window the focus back");
  }

  auto closing = compositor.closeAsleepRequest();
  closing.setWindow(second->window);
  if (!closing.send().wait().ok()) {
    failures += report("the window could not be closed");
  }
  if (!has(compositor, 0, kBack)) {
    failures += report("the window did not close");
  }
  return failures;
}
} // namespace desktop
