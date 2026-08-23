/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
  // No handle names one of these, so this is never what a receiver is told. It is here because the
  // kind is asked of every object rather than of the ones that happen to have reached user space.
  ObjectType type() const override { return ObjectType::kSemaphore; }

  static SemaphoreRef create(int initialCount, int maxCount);

  void release(int count = 1);

private:
  Semaphore(int initialCount, int maxCount);

  int maxCount_;
};
} // namespace desktop::kernel
