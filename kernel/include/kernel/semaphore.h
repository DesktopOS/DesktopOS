/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Semaphore object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <desktop/types.h>
#include <kernel/object.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {
class Semaphore;
typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

class Semaphore : public Object {
public:
  // No handle names one of these, so it has no type a receiver could be told, like the kernel's
  // other internal objects.
  ObjectType type() const override { return ObjectType::kNone; }

  static SemaphoreRef create(int initialCount, int maxCount);

  void release(int count = 1);

private:
  Semaphore(int initialCount, int maxCount);

  int maxCount_;
};
} // namespace desktop::kernel
