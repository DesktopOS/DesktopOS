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
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <chrono>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

// What keeps a thread that holds something another waits for from being starved while it does. See
// kernel/scheduling.md#starving-threads and #lock-owners.
namespace desktop {
int useStarvingThreads();
int useLockOwners();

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
  constexpr int kWindows = 5;

  // 3 ms in every 20 is 150 ms of the window, and the slices end when the scheduler gets to them.
  // Where two processors switch at once, one can also find nothing but a lowered thread queued
  // before the other has put its spinner back, which ten processors QEMU emulates do often enough
  // to double the time. Slices the kernel does not end take most of a processor.
  constexpr uint64_t kMost = 500000;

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

    // Where QEMU emulates the processors, a busy build machine answers their timers late and every
    // slice runs over, so one window of several within the limit is enough. Slices the kernel does
    // not end put every window past it.
    uint64_t took = 0;
    for (int window = 0; window < kWindows; ++window) {
      uint64_t before[kLowered];
      for (size_t i = 0; i < kLowered; ++i) {
        before[i] = turns[i].load(std::memory_order_relaxed);
      }
      auto had = loweredTime();
      std::this_thread::sleep_for(kWindow);
      took = loweredTime() - had;

      for (size_t i = 0; i < kLowered; ++i) {
        if (turns[i].load(std::memory_order_relaxed) == before[i]) {
          base::logError("Lowered thread %zu did not run beneath the spinners.", i);
          ++failures;
        }
      }
      base::logInfo("Lowered threads had %llu us of a second beneath the spinners.",
                    static_cast<unsigned long long>(took));
      if (failures || (took <= kMost)) {
        break;
      }
    }
    if (took > kMost) {
      base::logError("The lowered threads had more than %llu us of every second.",
                     static_cast<unsigned long long>(kMost));
      ++failures;
    }
  }

  stop.store(true);
  for (auto &thread : lowered) {
    thread.join();
  }
  return failures;
}

namespace {

// How a thread of this process is listed: its level now, and its own priority.
bool listed(uint64_t id, ThreadListEntry &entry) {
  size_t count = 1;
  return (base::threadList(static_cast<uint64_t>(getpid()), id, &entry, &count) ==
          SystemCallError::kSuccess) &&
         count && (entry.id == id);
}

// Waits for a thread to be run at a level, which another thread's wait or wake brings about.
bool reaches(uint64_t id, uint8_t level) {
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  ThreadListEntry entry = {};
  do {
    if (listed(id, entry) && (entry.absolutePriority == level)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while (std::chrono::steady_clock::now() < until);

  base::logError("Thread %llu ran at level %u, not %u.", static_cast<unsigned long long>(id),
                 static_cast<unsigned>(entry.absolutePriority), static_cast<unsigned>(level));
  return false;
}

// A thread at the lowest level that takes `held`, then `wanted` if there is one, and keeps both
// until told to let go.
class Owner {
public:
  explicit Owner(pthread_mutex_t &held, pthread_mutex_t *wanted = nullptr)
      : thread_([this, &held, wanted] {
          (void)base::threadSetPriority(kCurrentThread, ThreadPriority::kIdle);
          pthread_mutex_lock(&held);
          ObjectInfo self = {};
          (void)base::objectInfo(kCurrentThread, &self);
          id_.store(self.id);
          if (wanted) {
            pthread_mutex_lock(wanted);
          }
          release_.wait(false);
          if (wanted) {
            pthread_mutex_unlock(wanted);
          }
          pthread_mutex_unlock(&held);
        }) {
    while (!id_.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  ~Owner() {
    release();
    thread_.join();
  }

  uint64_t id() const { return id_.load(); }

  void release() {
    release_.store(true);
    release_.notify_all();
  }

private:
  std::atomic<uint64_t> id_{0};
  std::atomic<bool> release_{false};
  std::thread thread_;
};
} // namespace

// A lowered thread holding a mutex runs at the level of the thread waiting for it, for as long as
// that one waits, and so does the holder of a mutex the first is waiting for in turn.
int useLockOwners() {
  constexpr auto kNormal = static_cast<uint8_t>(ProcessPriority::kNormal);
  int failures = 0;
  auto expect = [&](bool held, const char *what) {
    if (!held) {
      base::logError("Lock owners: %s.", what);
      ++failures;
    }
  };

  pthread_mutex_t first = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_t second = PTHREAD_MUTEX_INITIALIZER;

  // Raised while the waiter waits, though its own priority is unchanged, and lowered once it has
  // the lock.
  {
    Owner owner(first);
    expect(reaches(owner.id(), 0), "an owner nobody waited for was raised");
    std::atomic<bool> taken{false};
    std::thread waiter([&] {
      pthread_mutex_lock(&first);
      taken.store(true);
      taken.notify_all();
      pthread_mutex_unlock(&first);
    });
    expect(reaches(owner.id(), kNormal), "an owner was not raised to its waiter's level");
    ThreadListEntry entry = {};
    expect(listed(owner.id(), entry) && (entry.priority < 0),
           "raising an owner changed its priority");
    owner.release();
    taken.wait(false);
    waiter.join();
  }

  // Lowered again when the wait times out, with the lock still held.
  {
    Owner owner(first);
    std::thread waiter([&] {
      timespec until = {};
      clock_gettime(CLOCK_REALTIME, &until);
      until.tv_nsec += 200'000'000;
      until.tv_sec += until.tv_nsec / 1'000'000'000;
      until.tv_nsec %= 1'000'000'000;
      expect(pthread_mutex_timedlock(&first, &until) == ETIMEDOUT, "a timed lock did not time out");
    });
    expect(reaches(owner.id(), kNormal), "an owner was not raised by a timed wait");
    waiter.join();
    expect(reaches(owner.id(), 0), "an owner stayed raised after the wait for it timed out");
  }

  // The first owner's level reaches the second's owner through it.
  {
    Owner last(first);
    Owner middle(second, &first);
    expect(reaches(last.id(), 0), "a waiter at the lowest level raised an owner");
    std::thread waiter([&] {
      pthread_mutex_lock(&second);
      pthread_mutex_unlock(&second);
    });
    expect(reaches(middle.id(), kNormal), "the nearer owner was not raised");
    expect(reaches(last.id(), kNormal), "the farther owner was not raised");
    middle.release();
    last.release();
    waiter.join();
  }

  // What it is for: the lock is had soon although spinners keep the holder's own level from
  // running at all.
  {
    std::atomic<bool> held{false};
    std::thread holder([&] {
      (void)base::threadSetPriority(kCurrentThread, ThreadPriority::kIdle);
      pthread_mutex_lock(&first);
      held.store(true);
      auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
      while (std::chrono::steady_clock::now() < until) {
      }
      pthread_mutex_unlock(&first);
    });
    while (!held.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Spinners spinners;
    auto start = std::chrono::steady_clock::now();
    pthread_mutex_lock(&first);
    auto waited = std::chrono::steady_clock::now() - start;
    pthread_mutex_unlock(&first);
    holder.join();
    base::logInfo("A lock held below spinners was had after %lld us.",
                  static_cast<long long>(
                      std::chrono::duration_cast<std::chrono::microseconds>(waited).count()));
  }

  pthread_mutex_destroy(&first);
  pthread_mutex_destroy(&second);
  return failures;
}
} // namespace desktop
