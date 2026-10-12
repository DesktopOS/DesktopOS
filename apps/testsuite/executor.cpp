/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Executors and other threads
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/log.h>
#include <string>
#include <thread>
#include <vector>

// Work posted to an executor from other threads runs on its thread in order, stop from another
// thread wakes a run waiting on its port, and a Delivery hands a worker thread's result to a
// coroutine. See library/executor.md, Other threads.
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

int useExecutorThreads() {
  using namespace desktop::executor_test;
  Checks checks;
  posting(checks);
  stopping(checks);
  delivering(checks);
  return checks.failures;
}
