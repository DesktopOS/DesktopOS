/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Synchronization support (base layer)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <desktop/kernelbase.h>
#include <desktop/types.h>

namespace desktop::kernel {
class Lock : private boost::noncopyable {
public:
  enum class Access { kShared, kExclusive };

  class Region {
  public:
    Region(Lock &lock, Access access = Access::kExclusive);
    ~Region();
    void release();

  private:
    Lock *lock_;
    Irql previous_;
  };

  virtual ~Lock();

  // Returns the interrupt protection level this processor was at before the lock raised it, which
  // the holder hands back to release. It belongs to the acquisition rather than to the lock: a
  // second processor can be waiting for the same lock, and a shared lock can have several holders
  // at once, so one slot inside the lock is one processor's level being restored by another --
  // which lowers a processor out of a critical section and lets an interrupt into the middle of it.
  virtual Irql acquire(Access access = Access::kExclusive) = 0;
  virtual void release(Irql previous) = 0;
};

class Spinlock : public Lock {
public:
  explicit Spinlock(Irql requiredIrql = Irql::kDispatch);
  Irql acquire(Access access = Access::kExclusive) override;
  void release(Irql previous) override;

private:
  static constexpr uintptr_t kMExclusive = 0x8000000000000000UL;
  Irql requiredIrql_;
  std::atomic_uintptr_t value_;
};
} // namespace desktop::kernel
