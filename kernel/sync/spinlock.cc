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

void Spinlock::acquire(Access access) {
  previousIrql_ = InterruptProtection::raise(requiredIrql_);

  if (access == Access::kExclusive) {
    //
    // Compare until the lock has no holders, then set the exclusive value.
    //
    uintptr_t uncontended = 0;
    while (!value_.compare_exchange_weak(uncontended, kMExclusive, std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
      uncontended = 0;
      _mm_pause();
    }
  } else {
    for (;;) {
      auto previous = value_.load();
      if (previous == kMExclusive) {
        continue;
      }

      //
      // Increment the shared count. If the count rolls over to be equivalent to the exclusive
      // value, continue waiting until other lock holders release.
      //
      auto newValue = previous + 1;
      if (newValue == kMExclusive) {
        continue;
      }

      //
      // Attempt to set the incremented lock value.
      //
      if (value_.compare_exchange_weak(previous, newValue, std::memory_order_acquire,
                                       std::memory_order_relaxed)) {
        break;
      }

      _mm_pause();
    }
  }
}

void Spinlock::release() {
  for (;;) {
    auto previous = value_.load();
    if (!previous) {
      panic("Spinlock released too many times");
    }

    if (previous == kMExclusive) {
      value_.store(0);
      break;
    }

    //
    // Attempt to set the decremented lock value.
    //
    if (value_.compare_exchange_weak(previous, previous - 1, std::memory_order_release,
                                     std::memory_order_relaxed)) {
      break;
    }

    _mm_pause();
  }

  InterruptProtection::lower(previousIrql_);
}
} // namespace desktop::kernel
