/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Executor queueing and other threads
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"
#include <algorithm>
#include <atomic>
#include <base/async.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/system/process.h>
#include <base/worker.h>
#include <memory>
#include <optional>
#include <signal.h>
#include <stdexcept>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

// Readying only queues, however many are queued, a frame destroyed while queued is not resumed,
// readying a coroutine that has finished ends the program in ready, and idle work waits for
// everything else. Work posted to an executor from
// other threads runs on its thread in order, stop from another thread wakes a run waiting on its
// port, a Delivery hands another thread's result to a coroutine, and a Worker runs functions in
// order on a thread of its own and gives what they return. See library/executor.md.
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

// Records `id` once per step, each taken when the executor is idle, then stops it.
base::Task idleSteps(base::Executor &executor, std::vector<int> &order, int id, int steps) {
  for (int step = 0; step < steps; ++step) {
    co_await executor.idle();
    order.push_back(id);
  }
  executor.stop();
}

base::Task recorded(std::vector<int> &order, int id) {
  order.push_back(id);
  co_return;
}

// Idle work waits for everything ready and for what the port holds, here work posted before the
// run, and drain leaves it waiting.
void idling(Checks &checks) {
  base::Executor executor;
  std::vector<int> order;
  executor.spawn(idleSteps(executor, order, 1, 2));
  executor.spawn(recorded(order, 2));
  executor.drain();
  checks.check(order == std::vector<int>{2}, "drain leaves idle work waiting");

  executor.post([&] { order.push_back(3); });
  executor.run();
  checks.check(order == std::vector<int>{2, 3, 1, 1},
               "idle work runs after ready and posted work, one step at a time");
}

// Finishes the first time it runs, destroying its frame.
base::Task finishing() { co_return; }

// Gives the test its coroutine's handle without suspending.
struct Recorded {
  std::coroutine_handle<> &into;
  bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> handle) noexcept {
    into = handle;
    return false;
  }
  void await_resume() const noexcept {}
};

// Readies a Task whose frame destroyed itself as it finished. Logged first, so nothing allocated
// after the frame is freed can take its memory.
void readyDestroyed() {
  base::Executor executor;
  base::logInfo("Raising software exception %d; the kernel should end this process.", SIGABRT);
  auto task = finishing();
  auto handle = task.handle;
  executor.spawn(task);
  executor.drain();
  executor.ready(handle);

  // Reached only if ready let it through: this resumes through the freed frame.
  executor.drain();
}

// Readies an Async that finished and is still held, so its frame is intact.
void readyFinished() {
  base::Executor executor;
  base::logInfo("Raising software exception %d; the kernel should end this process.", SIGABRT);
  std::coroutine_handle<> handle;
  auto finish = [&]() -> base::Async<int> {
    co_await Recorded{handle};
    co_return 0;
  };
  auto frame = finish();
  executor.ready(handle);

  // Reached only if ready let it through: this resumes a coroutine past its end.
  executor.drain();
}

// Each must end in ready with SIGABRT. Without the check, the drain after it resumes a coroutine
// that has finished, which typically faults instead.
void readyingFinished(Checks &checks) {
  checks.failures += runTestSuiteChild("--executor=destroyed", signalledExitCode(SIGABRT), {}, {}) +
                     runTestSuiteChild("--executor=finished", signalledExitCode(SIGABRT), {}, {});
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

void working(Checks &checks) {
  base::Executor executor;
  auto owner = std::this_thread::get_id();
  std::vector<int> order;
  std::optional<std::string> answered;
  auto here = true, ordered = false, returned = false, released = false, meanwhile = false;
  std::string thrown;
  auto work = [&]() -> base::Task {
    base::Worker worker(executor, "suite worker");

    // Given without being awaited, and awaited with those before it done.
    for (int index = 0; index < 20; ++index) {
      (void)worker.run([&order, index] { order.push_back(index); });
    }
    here = co_await worker.run([owner] { return std::this_thread::get_id() == owner; });
    ordered = order.size() == 20 && std::ranges::is_sorted(order);

    // What a function holds is gone by the time its answer is here.
    auto held = std::make_shared<int>(0);
    std::weak_ptr<int> watched = held;
    answered = co_await worker.run([held = std::move(held)] { return std::string("worked"); });
    released = watched.expired();
    returned = co_await worker.run([] {});

    try {
      (void)co_await worker.run([]() -> int { throw std::runtime_error("refused"); });
    } catch (const std::exception &caught) {
      thrown = caught.what();
    }

    // The executor goes on while a function waits for something it does.
    std::atomic<bool> gone = false;
    executor.post([&] { gone = true; });
    meanwhile = co_await worker.run([&gone] {
      for (int waited = 0; !gone && waited < 1000; ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      return gone.load();
    });
    executor.stop();
  };
  executor.spawn(work());
  executor.run();
  checks.check(!here, "a worker's functions run on another thread");
  checks.check(ordered, "a worker's functions run in the order given, awaited or not");
  checks.check(answered && *answered == "worked" && returned, "a function's answer is awaited");
  checks.check(released, "what a function captured is destroyed before its answer arrives");
  checks.check(thrown == "refused", "what a function throws is thrown where it is awaited");
  checks.check(meanwhile, "the executor runs while a worker's function does");

  // Destroying a worker runs what it was given, with nobody left to hear of it.
  std::atomic<int> finished = 0;
  {
    base::Worker worker(executor);
    for (int index = 0; index < 5; ++index) {
      (void)worker.run([&finished] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ++finished;
      });
    }
  }
  checks.check(finished == 5, "a worker finishes what it was given before it goes");
}
} // namespace
} // namespace desktop::executor_test

int useExecutorQueue() {
  using namespace desktop::executor_test;
  Checks checks;
  queueing(checks);
  readyingFinished(checks);
  idling(checks);
  return checks.failures;
}

int executorChild(const char *mode) {
  using namespace desktop::executor_test;
  if (!strcmp(mode, "destroyed")) {
    readyDestroyed();
  } else if (!strcmp(mode, "finished")) {
    readyFinished();
  } else {
    desktop::base::logError("No executor child is called %s.", mode);
  }
  return 1;
}

int useExecutorThreads() {
  using namespace desktop::executor_test;
  Checks checks;
  posting(checks);
  stopping(checks);
  runningAgain(checks);
  delivering(checks);
  working(checks);
  return checks.failures;
}
