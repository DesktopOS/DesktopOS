/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Synchronization support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <muon/object.h>
#include <muon/syncbase.h>
#include <muon/types.h>
#include <string>

namespace desktop::kernel {
class Semaphore;
typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

class ExportType Semaphore : public Object {
public:
  Export static SemaphoreRef Create(int initialCount, int maxCount, const std::string &path = "",
                                    CreateFlags flags = CreateFlags::kNone);

  Export int release(int count = 1);

private:
  Semaphore(int initialCount, int maxCount, const std::string &path, InternalFlags flags);

  int m_maxCount;
};
} // namespace desktop::kernel
