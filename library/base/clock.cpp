/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading the clocks
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/system/handle.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#if defined(__x86_64__)
#include <x86intrin.h>
#endif

// clockGet answered here, from the kernel's clock page, rather than by trapping: what every
// timestamp, timeout and clock_gettime asks. See ClockPage in <base/system/time.h> and
// kernel/time.md.
namespace {

using namespace desktop;

constexpr size_t kPageSize = 0x1000;

// The page, once mapped; Unavailable once it could not be, so this is not asked again.
std::atomic<const ClockPage *> Mapped{nullptr};
const auto *const Unavailable = reinterpret_cast<const ClockPage *>(1);

// The counter this machine's clocks are made of, if the page names the one this program can read.
#if defined(__x86_64__)
constexpr auto kSource = ClockSource::kTimeStampCounter;
uint64_t counter() {
  // As the kernel reads it: rdtsc could be answered before the loads that precede it, and so give a
  // time earlier than one another thread had already handed this one.
  unsigned processor = 0;
  return __rdtscp(&processor);
}
#elif defined(__aarch64__)
constexpr auto kSource = ClockSource::kVirtualCounter;
uint64_t counter() {
  uint64_t count;
  // As the kernel reads it: the isb keeps the read from being taken before what precedes it.
  asm volatile("isb\n"
               "mrs %0, cntvct_el0"
               : "=r"(count)
               :
               : "memory");
  return count;
}
#endif

// Mapped on the first read: three system calls, once, which a process that never reads a clock
// does not make.
const ClockPage *page() {
  auto *held = Mapped.load(std::memory_order_acquire);
  if (held) {
    return (held == Unavailable) ? nullptr : held;
  }

  const ClockPage *made = Unavailable;
  PagesetHandle handle;
  if (base::clockPage(&handle) == SystemCallError::kSuccess) {
    uintptr_t start = 0;
    VmarHandle vmar;
    if (base::vmarReserve(kCurrentAddressSpace, kPageSize, 0, &start, &vmar) ==
        SystemCallError::kSuccess) {
      VmarMapRequest request{};
      request.vmar = vmar;
      request.requestedStart = start;
      request.size = kPageSize;
      request.protection = MemoryPermissions::kRead;
      request.maximumProtection = MemoryPermissions::kRead;
      request.cache = MemoryCache::kWriteBack;
      request.pageset = handle;

      uintptr_t at = 0;
      if (base::vmarMap(&request, &at) == SystemCallError::kSuccess) {
        constexpr char kLabel[] = "clock";
        base::vmarLabel(vmar, kLabel, sizeof(kLabel) - 1, start);
        made = reinterpret_cast<const ClockPage *>(at);
      }
    }
    base::handleClose(handle);
  }

  // A thread that lost the race uses the winner's; its own page stays mapped, unused.
  const ClockPage *expected = nullptr;
  if (!Mapped.compare_exchange_strong(expected, made, std::memory_order_acq_rel)) {
    made = expected;
  }
  return (made == Unavailable) ? nullptr : made;
}

// The clock in microseconds, as the kernel computes it, or false where the page cannot say. A
// seqlock's reader: the figures are taken between two reads of an even, unchanged sequence.
bool read(Clock clock, uint64_t &microseconds) {
  const auto *at = page();
  if (!at) {
    return false;
  }

  for (;;) {
    auto sequence = __atomic_load_n(&at->sequence, __ATOMIC_ACQUIRE);
    if (sequence & 1) {
      continue;
    }

    auto source = __atomic_load_n(&at->source, __ATOMIC_RELAXED);
    auto multiplier = __atomic_load_n(&at->multiplier, __ATOMIC_RELAXED);
    auto offset = __atomic_load_n(&at->counterOffset, __ATOMIC_RELAXED);
    auto realtime = __atomic_load_n(&at->realtimeOffset, __ATOMIC_RELAXED);
    auto count = counter();
    std::atomic_thread_fence(std::memory_order_acquire);
    if (__atomic_load_n(&at->sequence, __ATOMIC_RELAXED) != sequence) {
      continue;
    }

    if ((source != static_cast<uint32_t>(kSource)) || !multiplier) {
      return false;
    }

    microseconds = counterMicroseconds(count + offset, multiplier);
    if (clock == Clock::kRealtime) {
      microseconds += realtime;
    }
    return true;
  }
}
} // namespace

extern "C" long __desktop_clockGet(long clock, void *nanoseconds) {
  auto which = static_cast<Clock>(clock);
  uint64_t microseconds = 0;
  if (nanoseconds && ((which == Clock::kRealtime) || (which == Clock::kMonotonic)) &&
      read(which, microseconds)) {
    // 2^64 nanoseconds is over five centuries, from the epoch or from boot, as the kernel says.
    *static_cast<uint64_t *>(nanoseconds) = microseconds * 1000;
    return static_cast<long>(SystemCallError::kSuccess);
  }

  return __desktop_trap_clockGet(clock, nanoseconds);
}
