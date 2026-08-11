/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Spinlock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace desktop::kernel {

Spinlock::Spinlock(Irql irql) : requiredIrql_(irql), value_(0) {
  if ((irql < Irql::kDispatch) || (irql > Irql::kHigh)) {
    panic("Invalid interrupt protection level supplied to spinlock");
  }
}

Irql Spinlock::acquire(Access access) {
  // Raised before the lock is taken, because the point of the level is to keep this processor from
  // being interrupted into something that would want the same lock. The level it was at goes back
  // to the caller rather than into the lock, for the reason Lock::acquire gives.
  auto previousIrql = InterruptProtection::raise(requiredIrql_);

  if (access == Access::kExclusive) {
    // Compare until the lock has no holders, then set the exclusive value.
    uintptr_t uncontended = 0;
    while (!value_.compare_exchange_weak(uncontended, kMExclusive, std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
      uncontended = 0;
      _mm_pause();
    }

    return previousIrql;
  }

  for (;;) {
    auto previous = value_.load();
    if (previous == kMExclusive) {
      _mm_pause();
      continue;
    }

    // Increment the shared count. If the count rolls over to be equivalent to the exclusive
    // value, continue waiting until other lock holders release.
    auto newValue = previous + 1;
    if (newValue == kMExclusive) {
      _mm_pause();
      continue;
    }

    // Attempt to set the incremented lock value.
    if (value_.compare_exchange_weak(previous, newValue, std::memory_order_acquire,
                                     std::memory_order_relaxed)) {
      return previousIrql;
    }

    _mm_pause();
  }
}

void Spinlock::release(Irql previousIrql) {
  for (;;) {
    auto previous = value_.load();
    if (!previous) {
      panic("Spinlock released too many times");
    }

    if (previous == kMExclusive) {
      value_.store(0, std::memory_order_release);
      break;
    }

    // Attempt to set the decremented lock value.
    if (value_.compare_exchange_weak(previous, previous - 1, std::memory_order_release,
                                     std::memory_order_relaxed)) {
      break;
    }

    _mm_pause();
  }

  InterruptProtection::lower(previousIrql);
}
} // namespace desktop::kernel
