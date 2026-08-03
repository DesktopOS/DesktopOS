/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Synchronization support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <desktop/object.h>
#include <desktop/syncbase.h>
#include <desktop/types.h>
#include <string>

namespace desktop::kernel {
class Semaphore;
typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

class ExportType Semaphore : public Object {
public:
  Export static SemaphoreRef create(int initialCount, int maxCount, const std::string &path = "",
                                    CreateFlags flags = CreateFlags::kNone);

  Export int release(int count = 1);

private:
  Semaphore(int initialCount, int maxCount, const std::string &path, InternalFlags flags);

  int maxCount_;
};
} // namespace desktop::kernel
