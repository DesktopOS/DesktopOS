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

Lock::Region::Region(Lock &lock, Access access) : m_lock(&lock) { m_lock->acquire(access); }

Lock::Region::~Region() {
  if (m_lock) {
    m_lock->release();
  }
}

void Lock::Region::release() {
  m_lock->release();
  m_lock = nullptr;
}
} // namespace desktop::kernel
