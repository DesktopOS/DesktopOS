/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starving threads and lock owners
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <chrono>
#include <thread>
#include <unistd.h>
#include <vector>

// What keeps a thread that holds something another waits for from being starved while it does. See
// kernel/scheduling.md#starving-threads.
namespace desktop {
int useStarvingThreads();

namespace {

// Threads that never block, one more than there are processors, so nothing below them runs unless
// the kernel sees to it. Stopped and joined on destruction.
class Spinners {
public:
  Spinners() {
    auto count = std::thread::hardware_concurrency() + 1;
    for (unsigned i = 0; i < count; ++i) {
      threads_.emplace_back([this] {
        while (!stop_.load(std::memory_order_relaxed)) {
        }
      });
    }
  }

  ~Spinners() {
    stop_.store(true, std::memory_order_relaxed);
    for (auto &thread : threads_) {
      thread.join();
    }
  }

private:
  std::atomic<bool> stop_{false};
  std::vector<std::thread> threads_;
};

// The processor time this process's threads at the lowest level have had, in microseconds.
uint64_t loweredTime() {
  uint64_t total = 0;
  uint64_t after = 0;
  for (;;) {
    ThreadListEntry entries[32];
    size_t count = std::size(entries);
    if ((base::threadList(static_cast<uint64_t>(getpid()), after, entries, &count) !=
         SystemCallError::kSuccess) ||
        !count) {
      return total;
    }
    for (size_t i = 0; i < count; ++i) {
      if (entries[i].priority < 0) {
        total += entries[i].processorMicroseconds;
      }
    }
    after = entries[count - 1].id + 1;
  }
}
} // namespace

// Lowered threads beneath spinners on every processor each still run, and together take no more
// than the share the kernel sets aside for them.
int useStarvingThreads() {
  constexpr size_t kLowered = 8;
  constexpr auto kWindow = std::chrono::seconds(1);

  // 3 ms in every 20 is 150 ms of the window. The slices end when the scheduler gets to them, so
  // twice that.
  constexpr uint64_t kMost = 300000;

  std::atomic<bool> stop{false};
  std::atomic<uint64_t> turns[kLowered] = {};
  std::vector<std::thread> lowered;
  std::atomic<size_t> ready{0};
  for (auto &counter : turns) {
    lowered.emplace_back([&] {
      (void)base::threadSetLatency(ThreadLatency::kBackground);
      (void)base::threadSetPriority(kCurrentThread, ThreadPriority::kIdle);
      ready.fetch_add(1);
      while (!stop.load(std::memory_order_relaxed)) {
        counter.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  while (ready.load() < kLowered) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  int failures = 0;
  {
    Spinners spinners;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    uint64_t before[kLowered];
    for (size_t i = 0; i < kLowered; ++i) {
      before[i] = turns[i].load(std::memory_order_relaxed);
    }
    auto had = loweredTime();
    std::this_thread::sleep_for(kWindow);
    auto took = loweredTime() - had;

    for (size_t i = 0; i < kLowered; ++i) {
      if (turns[i].load(std::memory_order_relaxed) == before[i]) {
        base::logError("Lowered thread %zu did not run beneath the spinners.", i);
        ++failures;
      }
    }
    if (took > kMost) {
      base::logError("The lowered threads took %llu us of a second beneath the spinners.",
                     static_cast<unsigned long long>(took));
      ++failures;
    }
    base::logInfo("Lowered threads had %llu us of a second beneath the spinners.",
                  static_cast<unsigned long long>(took));
  }

  stop.store(true);
  for (auto &thread : lowered) {
    thread.join();
  }
  return failures;
}
} // namespace desktop
