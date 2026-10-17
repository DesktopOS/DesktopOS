/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Executor queueing and other threads
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/async.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/log.h>
#include <string>
#include <thread>
#include <vector>

// Readying only queues, however many are queued, and a frame destroyed while queued is not
// resumed. Work posted to an executor from other threads runs on its thread in order, stop from
// another thread wakes a run waiting on its port, and a Delivery hands a worker thread's result to
// a coroutine. See library/executor.md.
namespace desktop::executor_test {
namespace {
struct Checks {
  int failures = 0;
  void check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Executor threads: %s.", message);
      ++failures;
    }
  }
};

// Holds the coroutine awaiting it, for the test to ready by hand.
struct Held {
  std::coroutine_handle<> waiter;
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> handle) noexcept { waiter = handle; }
  void await_resume() const noexcept {}
};

// Parameters rather than captures, which would dangle once the temporary lambda is gone.
base::Task counted(const bool &spawning, int &ran, int &ranInside) {
  ++ran;
  ranInside += spawning;
  co_return;
}

void queueing(Checks &checks) {
  base::Executor executor;

  // Hundreds, readied from inside a running coroutine.
  constexpr int kSpawned = 500;
  bool spawning = false;
  int ran = 0, ranInside = 0;
  auto spawner = [&]() -> base::Task {
    spawning = true;
    for (int index = 0; index < kSpawned; ++index) {
      executor.spawn(counted(spawning, ran, ranInside));
    }
    spawning = false;
    co_return;
  };
  executor.spawn(spawner());
  executor.drain();
  checks.check(ran == kSpawned && !ranInside, "readying queues without resuming, however many");

  Held held;
  bool resumed = false;
  auto waiting = [&]() -> base::Async<int> {
    co_await held;
    resumed = true;
    co_return 0;
  };
  {
    auto frame = waiting();
    executor.ready(held.waiter);
  }
  executor.drain();
  checks.check(!resumed, "a frame destroyed while queued is not resumed");
}

void posting(Checks &checks) {
  base::Executor executor;
  auto owner = std::this_thread::get_id();
  std::vector<int> ran;
  bool elsewhere = false;
  constexpr int kPosts = 200;
  // More posts than a port holds packets, from two threads at once.
  std::thread first([&] {
    for (int index = 0; index < kPosts; index += 2) {
      executor.post([&, index] {
        elsewhere = elsewhere || std::this_thread::get_id() != owner;
        ran.push_back(index);
      });
    }
  });
  std::thread second([&] {
    for (int index = 1; index < kPosts; index += 2) {
      executor.post([&, index] { ran.push_back(index); });
    }
  });
  first.join();
  second.join();
  executor.post([&] { executor.stop(); });
  executor.run();
  checks.check(ran.size() == kPosts && !elsewhere, "posted work all runs on the executor's thread");
  bool ordered = true;
  int lastEven = -2, lastOdd = -1;
  for (auto index : ran) {
    auto &last = index % 2 ? lastOdd : lastEven;
    ordered = ordered && index > last;
    last = index;
  }
  checks.check(ordered, "each thread's posts run in the order posted");
}

void stopping(Checks &checks) {
  base::Executor executor;
  std::atomic<bool> stopped = false;
  std::thread stopper([&] {
    // Long enough that the run is waiting on its port.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stopped = true;
    executor.stop();
  });
  executor.run();
  stopper.join();
  checks.check(stopped, "stop from another thread wakes a run waiting on its port");
}

// A run stopped from posted work leaves its stop's wake behind, which the next run takes. Work
// posted from another thread during that run must still wake it. Before the fix, the taken wake
// left the executor believing one was on its way, and this hung.
void runningAgain(Checks &checks) {
  base::Executor executor;
  executor.post([&] { executor.stop(); });
  executor.run();
  bool ran = false;
  std::thread poster([&] {
    // Long enough that the second run has taken the stale wake and is waiting on its port.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    executor.post([&] {
      ran = true;
      executor.stop();
    });
  });
  executor.run();
  poster.join();
  checks.check(ran, "a run after a stop wakes for work posted from another thread");
}

void delivering(Checks &checks) {
  base::Executor executor;
  std::optional<std::string> got;
  std::optional<int> abandoned = 1;
  std::vector<std::thread> workers;
  auto wait = [&]() -> base::Task {
    base::Delivery<std::string> delivery(executor);
    auto sender = delivery.sender();
    workers.emplace_back([sender] { sender(std::string("worked")); });
    got = co_await delivery;

    base::Delivery<int> forgotten(executor);
    workers.emplace_back([sender = forgotten.sender()] {});
    abandoned = co_await forgotten;
    executor.stop();
  };
  executor.spawn(wait());
  executor.run();
  for (auto &worker : workers) {
    worker.join();
  }
  executor.drain();
  checks.check(got && *got == "worked", "a delivery resumes its coroutine with the value");
  checks.check(!abandoned, "a delivery whose senders are gone resumes with nothing");
}
} // namespace
} // namespace desktop::executor_test

int useExecutorQueue() {
  using namespace desktop::executor_test;
  Checks checks;
  queueing(checks);
  return checks.failures;
}

int useExecutorThreads() {
  using namespace desktop::executor_test;
  Checks checks;
  posting(checks);
  stopping(checks);
  runningAgain(checks);
  delivering(checks);
  return checks.failures;
}
