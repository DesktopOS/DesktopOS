/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Semaphore class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "sync_int.h"

namespace desktop::kernel {

Semaphore::Semaphore(int initialCount, int maxCount)
    : Object(Wait::kCounting, kSignalReady, 0, initialCount), maxCount_(maxCount) {}

SemaphoreRef Semaphore::create(int initialCount, int maxCount) {
  if ((initialCount < 0) || (maxCount <= 0) || (initialCount > maxCount)) {
    throw InvalidParameterException();
  }

  return (new Semaphore(initialCount, maxCount))->makeShared<Semaphore>();
}

void Semaphore::release(int count) { signal(count, maxCount_); }
} // namespace desktop::kernel
