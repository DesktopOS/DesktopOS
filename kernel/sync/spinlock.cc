/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Spinlock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace desktop::kernel {

Spinlock::Spinlock(Irql irql) : m_requiredIrql(irql), m_value(0) {
  if ((irql < Irql::kDispatch) || (irql > Irql::kHigh)) {
    panic("Invalid interrupt protection level supplied to spinlock");
  }
}

void Spinlock::acquire(Access access) {
  m_previousIrql = InterruptProtection::raise(m_requiredIrql);

  if (access == Access::kExclusive) {
    //
    // Compare until the lock has no holders, then set the exclusive value.
    //
    uintptr_t uncontended = 0;
    while (!m_value.compare_exchange_weak(uncontended, kMExclusive, std::memory_order_acquire,
                                          std::memory_order_relaxed)) {
      uncontended = 0;
      _mm_pause();
    }
  } else {
    for (;;) {
      auto previous = m_value.load();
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
      if (m_value.compare_exchange_weak(previous, newValue, std::memory_order_acquire,
                                        std::memory_order_relaxed)) {
        break;
      }

      _mm_pause();
    }
  }
}

void Spinlock::release() {
  for (;;) {
    auto previous = m_value.load();
    if (!previous) {
      panic("Spinlock released too many times");
    }

    if (previous == kMExclusive) {
      m_value.store(0);
      break;
    }

    //
    // Attempt to set the decremented lock value.
    //
    if (m_value.compare_exchange_weak(previous, previous - 1, std::memory_order_release,
                                      std::memory_order_relaxed)) {
      break;
    }

    _mm_pause();
  }

  InterruptProtection::lower(m_previousIrql);
}
} // namespace desktop::kernel
