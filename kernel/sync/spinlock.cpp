/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Spinlock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "sync_int.h"

namespace desktop::kernel {

// The level this processor was at before the lock raised it is the region's, not the lock's. One
// region is one acquisition, which is exactly what the level belongs to.
Spinlock::Region::Region(Spinlock &lock, Access access)
    : lock_(&lock), previous_(lock.acquire(access)) {}

Spinlock::Region::~Region() {
  if (lock_) {
    lock_->release(previous_);
  }
}

void Spinlock::Region::release() {
  if (lock_) {
    lock_->release(previous_);
    lock_ = nullptr;
  }
}

Spinlock::Spinlock(Irql irql) noexcept : requiredIrql_(irql), value_(0) {
  if ((irql < Irql::kDispatch) || (irql > Irql::kHigh)) {
    panic("Invalid interrupt protection level supplied to spinlock");
  }
}

Irql Spinlock::acquire(Access access) {
  // Raised before the lock is taken, because the point of the level is to keep this processor from
  // being interrupted into something that would want the same lock. The level it was at goes back
  // to the caller rather than into the lock, for the reason acquire gives.
  auto previousIrql = InterruptProtection::raise(requiredIrql_);

  if (access == Access::kExclusive) {
    // Compare until the lock has no holders, then set the exclusive value.
    uintptr_t uncontended = 0;
    while (!value_.compare_exchange_weak(uncontended, kMExclusive, std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
      uncontended = 0;
      cpuRelax();
    }

    return previousIrql;
  }

  for (;;) {
    auto previous = value_.load();
    if (previous == kMExclusive) {
      cpuRelax();
      continue;
    }

    // Increment the shared count. If the count rolls over to be equivalent to the exclusive
    // value, continue waiting until other lock holders release.
    auto newValue = previous + 1;
    if (newValue == kMExclusive) {
      cpuRelax();
      continue;
    }

    // Attempt to set the incremented lock value.
    if (value_.compare_exchange_weak(previous, newValue, std::memory_order_acquire,
                                     std::memory_order_relaxed)) {
      return previousIrql;
    }

    cpuRelax();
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

    cpuRelax();
  }

  InterruptProtection::lower(previousIrql);
}
} // namespace desktop::kernel
