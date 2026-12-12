/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest test
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <atomic>
#include <base/log.h>
#include <base/system/handle.h>
#include <chrono>
#include <stdint.h>
#include <thread>

namespace desktop::guest_test {

// How many checks have failed, which is GuestTest's exit code.
inline std::atomic<int> failures = 0;

inline bool check(const char *what, bool passed) {
  if (!passed) {
    base::logError("Guests: %s.", what);
    ++failures;
  }
  return passed;
}

inline bool expect(const char *what, SystemCallError error,
                   SystemCallError wanted = SystemCallError::kSuccess) {
  if (error != wanted) {
    base::logError("Guests: %s returned %d, not %d.", what, static_cast<int>(error),
                   static_cast<int>(wanted));
    ++failures;
  }
  return error == wanted;
}

// Waits for a guest or another thread, for no longer than any of them should take: one that failed
// never gets there.
template <typename Condition> bool waitFor(const char *what, Condition reached) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!reached()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return check(what, false);
    }
    std::this_thread::yield();
  }
  return true;
}

// Has TestService create a guest that this process pays for, as a monitor is given one by the
// service that may create them. The error is guestCreate's, or that of reaching the service.
SystemCallError createGuest(GuestHandle &guest, VmarHandle &memory);

#if defined(__x86_64__)
// Whether QEMU emulates this processor. It has bugs that a guest can set off, which end QEMU or
// leave it hung (kernel/guests.md#testing).
bool isEmulated();
#endif

// Runs `guests` guests of random code, from seed `seed` on, each of their processors until it has
// returned to the monitor `steps` times. Returns how many answers were wrong (random.cpp, and
// aarch64_random.cpp on aarch64).
int runRandomGuests(uint64_t seed, uint64_t guests, uint64_t steps);
} // namespace desktop::guest_test
