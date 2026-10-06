/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   OpenBSD compatibility layer: the host boundary
 *   Desktop Drivers
 **********************************************************/
#include "host.h"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unistd.h>
#if __has_include(<sys/random.h>)
// getentropy's home on the build machine; the system's C library declares it in <unistd.h>.
#include <sys/random.h>
#endif
#include <unordered_map>

// The C++ library's threads, mutex and clocks behind host.h, so the layer runs the same in a
// driver and in a native test.
namespace desktop::wireless::bsd {
namespace {
// The layer's threads run until the process ends, so what they use is never destroyed: a static
// destructor running at exit would pull it from under them.
//
// The kernel lock. OpenBSD's is recursive, so the depth is per thread, and a sleep gives up every
// level and takes them all back.
std::mutex &kernelLock = *new std::mutex;
thread_local unsigned depth = 0;

struct Sleeper {
  std::condition_variable woken;
  bool signalled = false;
};

// Sleepers by channel, oldest first. Guarded by the kernel lock: only its holder sleeps or wakes.
std::unordered_map<const volatile void *, std::deque<Sleeper *>> &sleepers =
    *new std::unordered_map<const volatile void *, std::deque<Sleeper *>>;

void standardLog(int level, const char *text) { std::fprintf(stderr, "[%d] %s\n", level, text); }

void (*logSink)(int, const char *) = standardLog;

struct Started {
  void (*function)(void *);
  void *argument;
};
} // namespace
} // namespace desktop::wireless::bsd

using namespace desktop::wireless::bsd;

extern "C" {

void bsd_host_lock(void) {
  if (depth++ == 0) {
    kernelLock.lock();
  }
}

void bsd_host_unlock(void) {
  if (--depth == 0) {
    kernelLock.unlock();
  }
}

int bsd_host_locked(void) { return depth != 0; }

int bsd_host_sleep(const volatile void *channel, uint64_t nanoseconds) {
  if (depth == 0) {
    bsd_host_panic("sleeping without the kernel lock");
  }

  Sleeper sleeper;
  auto &queue = sleepers[channel];
  queue.push_back(&sleeper);

  // Gives up every level for the wait, as one unique_lock over the mutex the caller holds.
  auto held = depth;
  depth = 0;
  std::unique_lock<std::mutex> lock(kernelLock, std::adopt_lock);
  bool timedOut = false;
  if (nanoseconds == 0) {
    sleeper.woken.wait(lock, [&] { return sleeper.signalled; });
  } else {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(nanoseconds);
    timedOut = !sleeper.woken.wait_until(lock, deadline, [&] { return sleeper.signalled; });
  }
  lock.release();
  depth = held;

  if (timedOut) {
    auto &waiting = sleepers[channel];
    for (auto at = waiting.begin(); at != waiting.end(); ++at) {
      if (*at == &sleeper) {
        waiting.erase(at);
        break;
      }
    }
    if (waiting.empty()) {
      sleepers.erase(channel);
    }
  }
  return timedOut ? 1 : 0;
}

void bsd_host_wakeup(const volatile void *channel, int one) {
  auto found = sleepers.find(channel);
  if (found == sleepers.end()) {
    return;
  }
  auto &queue = found->second;
  while (!queue.empty()) {
    auto *sleeper = queue.front();
    queue.pop_front();
    sleeper->signalled = true;
    sleeper->woken.notify_one();
    if (one) {
      break;
    }
  }
  if (queue.empty()) {
    sleepers.erase(found);
  }
}

int bsd_host_thread(void (*function)(void *), void *argument, const char *name) {
  (void)name;
  try {
    std::thread([function, argument] {
      bsd_host_lock();
      function(argument);
      bsd_host_unlock();
    }).detach();
  } catch (...) {
    return -1;
  }
  return 0;
}

void bsd_host_delay(uint64_t microseconds) {
  std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
}

uint64_t bsd_host_uptime(void) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

uint64_t bsd_host_realtime(void) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count());
}

void *bsd_host_allocate(size_t size, int zero) {
  return zero ? std::calloc(1, size == 0 ? 1 : size) : std::malloc(size == 0 ? 1 : size);
}

void bsd_host_free(void *memory) { std::free(memory); }

void bsd_host_random(void *buffer, size_t size) {
  auto *bytes = static_cast<unsigned char *>(buffer);
  while (size != 0) {
    // getentropy fills at most 256 bytes a call.
    auto chunk = size < 256 ? size : 256;
    if (getentropy(bytes, chunk) != 0) {
      bsd_host_panic("getentropy failed");
    }
    bytes += chunk;
    size -= chunk;
  }
}

void bsd_host_set_log(void (*sink)(int, const char *)) { logSink = sink ? sink : standardLog; }

void bsd_host_log(int level, const char *text) { logSink(level, text); }

void bsd_host_panic(const char *text) {
  logSink(0, text);
  std::abort();
}
}
