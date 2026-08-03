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
class ExportType Lock : private boost::noncopyable {
public:
  enum class Access { kShared, kExclusive };

  class ExportType Region {
  public:
    Export Region(Lock &lock, Access access = Access::kExclusive);
    Export ~Region();
    void release();

  private:
    Lock *lock_;
  };

  Export virtual ~Lock();
  Export virtual void acquire(Access access = Access::kExclusive) = 0;
  Export virtual void release() = 0;
};

class ExportType Spinlock : public Lock {
public:
  Export explicit Spinlock(Irql requiredIrql = Irql::kDispatch);
  Export void acquire(Access access = Access::kExclusive) override;
  Export void release() override;

private:
  static constexpr uintptr_t kMExclusive = 0x8000000000000000UL;
  Irql previousIrql_;
  Irql requiredIrql_;
  std::atomic_uintptr_t value_;
};
} // namespace desktop::kernel
