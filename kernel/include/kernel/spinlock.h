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

// Which locks count as the same lock for the order checker: every lock named the same is one class,
// wherever it is declared, as every channel's lock is. See kernel/lock-order.md.
//
// Compile-time only, so that a production kernel, which has no checker, holds none of the names.
class LockClass {
public:
#ifdef DBG
  consteval LockClass(const char *name) : name_(name) {}
  const char *name() const { return name_; }

private:
  const char *name_;
#else
  consteval LockClass(const char *) {}
#endif
};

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

  explicit Spinlock(LockClass lockClass, Irql requiredIrql = Irql::kDispatch) noexcept;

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

#ifdef DBG
  friend class LockOrder;

  const char *className_;

  // The checker's number for the class, or zero until this lock is first taken.
  uint16_t classIndex_ = 0;
#endif
};

// The lock on one interrupt line's handlers. A type of its own so that an array of them can be
// built, since each takes the level of a line that is not configured yet.
class InterruptLineLock : public Spinlock {
public:
  explicit InterruptLineLock(Irql irql = Irql::kDispatch) noexcept
      : Spinlock("interrupt line", irql) {}
};

#ifdef DBG
// One lock this processor holds, for the order checker.
struct HeldLock {
  const Spinlock *lock;
  uint16_t classIndex;
  Irql level;
  bool shared;
};

// What this processor holds, oldest first. The levels never fall going up the list, since a lock
// cannot be taken below the current level. Slots at and past `count` are always zero, which is what
// lets an interrupt read the list while the code it interrupted is partway through changing it; see
// kernel/lock-order.md.
struct HeldLocks {
  static constexpr unsigned kCapacity = 32;
  HeldLock entries[kCapacity];
  unsigned count;
};

// Turns the order checker on. The boot processor calls it once its control block can be read, which
// is before anything else that needs one.
void lockOrderStart();

// Exercises each report on locks of its own. Called once at startup, on one processor.
void lockOrderSelfTest();
#endif
} // namespace desktop::kernel
