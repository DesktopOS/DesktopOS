/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Spinlock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "sync_int.h"

namespace desktop::kernel {

// The previous level belongs to the region (one acquisition), not the lock.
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

#ifdef DBG
void lockOrderCheckLevel(const Spinlock &lock);
void lockOrderAcquired(Spinlock &lock, Spinlock::Access access);
void lockOrderReleased(const Spinlock &lock, Irql previous);
#endif

#ifdef DBG
Spinlock::Spinlock(LockClass lockClass, Irql irql) noexcept
    : requiredIrql_(irql), value_(0), className_(lockClass.name()) {
#else
Spinlock::Spinlock(LockClass, Irql irql) noexcept : requiredIrql_(irql), value_(0) {
#endif
  if ((irql < Irql::kDispatch) || (irql > Irql::kHigh)) {
    panic("Invalid interrupt protection level supplied to spinlock");
  }
}

Irql Spinlock::acquire(Access access) {
#ifdef DBG
  lockOrderCheckLevel(*this);
#endif

  // Raise before taking the lock, so this processor cannot be interrupted into code wanting the
  // same lock. The previous level is returned to the caller rather than stored in the lock; see
  // acquire.
  auto previousIrql = InterruptProtection::raise(requiredIrql_);

#ifdef DBG
  // Before waiting for it, so that a deadlock this order would cause is reported rather than hung
  // in.
  lockOrderAcquired(*this, access);
#endif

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
#ifdef DBG
  lockOrderReleased(*this, previousIrql);
#endif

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
