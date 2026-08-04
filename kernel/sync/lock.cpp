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

Lock::Region::Region(Lock &lock, Access access) : lock_(&lock) { lock_->acquire(access); }

Lock::Region::~Region() {
  if (lock_) {
    lock_->release();
  }
}

void Lock::Region::release() {
  lock_->release();
  lock_ = nullptr;
}
} // namespace desktop::kernel
