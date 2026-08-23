/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The kernel's only lock. It spins rather than blocking, and it raises this processor's interrupt
// protection level for as long as it is held, because what it is mostly protecting things from is
// this same processor being interrupted into code that wants the same lock.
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

  // Returns the interrupt protection level this processor was at before the lock raised it, which
  // the holder hands back to release. It belongs to the acquisition rather than to the lock: a
  // second processor can be waiting for the same lock, and a shared lock can have several holders
  // at once, so one slot inside the lock is one processor's level being restored by another --
  // which lowers a processor out of a critical section and lets an interrupt into the middle of it.
  Irql acquire(Access access = Access::kExclusive);
  void release(Irql previous);

private:
  static constexpr uintptr_t kMExclusive = 0x8000000000000000UL;
  Irql requiredIrql_;
  std::atomic_uintptr_t value_;
};
} // namespace desktop::kernel
