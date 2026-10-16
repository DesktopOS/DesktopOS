/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Spinlock class
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <desktop/types.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// The kernel's only lock. It spins rather than blocking, and raises this processor's interrupt
// protection level while held, since the main hazard is this processor being interrupted into code
// that wants the same lock.
class Spinlock : private boost::noncopyable {
public:
  enum class Access { kShared, kExclusive };

  class Region {
  public:
    Region(Spinlock &lock, Access access = Access::kExclusive);
    ~Region();
    void release();

  private:
    Spinlock *lock_;
    Irql previous_;
  };

  explicit Spinlock(Irql requiredIrql = Irql::kDispatch) noexcept;

  // Returns the level this processor was at before the lock raised it, which the holder passes back
  // to release. It belongs to the acquisition, not the lock: other processors may be waiting, and a
  // shared lock can have several holders, so a single slot in the lock would let one processor
  // restore another's level, dropping it out of a critical section mid-way.
  Irql acquire(Access access = Access::kExclusive);
  void release(Irql previous);

private:
  static constexpr uintptr_t kMExclusive = 0x8000000000000000UL;
  Irql requiredIrql_;
  std::atomic_uintptr_t value_;
};
} // namespace desktop::kernel
