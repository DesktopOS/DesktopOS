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
#include <kernel/lock.h>
#include <kernel/object.h>
#include <string>

namespace desktop::kernel {
class Semaphore;
typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

class Semaphore : public Object {
public:
  static SemaphoreRef create(int initialCount, int maxCount, const std::string &path = "",
                             CreateFlags flags = CreateFlags::kNone);

  int release(int count = 1);

private:
  Semaphore(int initialCount, int maxCount, const std::string &path, InternalFlags flags);

  int maxCount_;
};
} // namespace desktop::kernel
