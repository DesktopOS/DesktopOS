/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Lock class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace desktop::kernel {

Lock::~Lock() {}

// The level this processor was at before the lock raised it is the region's, not the lock's. One
// region is one acquisition, which is exactly what the level belongs to.
Lock::Region::Region(Lock &lock, Access access) : lock_(&lock), previous_(lock.acquire(access)) {}

Lock::Region::~Region() {
  if (lock_) {
    lock_->release(previous_);
  }
}

void Lock::Region::release() {
  if (lock_) {
    lock_->release(previous_);
    lock_ = nullptr;
  }
}
} // namespace desktop::kernel
