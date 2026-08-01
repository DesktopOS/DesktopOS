/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Semaphore class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/sync.h>

namespace desktop::kernel {

Semaphore::Semaphore(int initialCount, int maxCount, const std::string &path, InternalFlags flags)
    : Object(path, flags, initialCount), m_maxCount(maxCount) {
  initializationComplete();
}

SemaphoreRef Semaphore::Create(int initialCount, int maxCount, const std::string &path,
                               CreateFlags flags) {
  if ((initialCount < 0) || (maxCount <= 0) || (initialCount > maxCount) ||
      isSet(flags, CreateFlags::kCreateOnly | CreateFlags::kOpenOnly) ||
      isSet(flags, CreateFlags::kDirectory)) {
    throw InvalidParameterException();
  }

  InternalFlags internal = InternalFlags::kWaitableSync;
  if (isSet(flags, CreateFlags::kPersistent)) {
    internal |= InternalFlags::kPersistent;
  }

  if (path.empty()) {
    if (isSet(flags, CreateFlags::kOpenOnly)) {
      throw InvalidParameterException();
    }

    return (new Semaphore(initialCount, maxCount, path, internal))->makeShared<Semaphore>();
  }

  if (isSet(flags, CreateFlags::kCreateOnly)) {
    return (new Semaphore(initialCount, maxCount, path, internal))->makeShared<Semaphore>();
  } else if (isSet(flags, CreateFlags::kOpenOnly)) {
    return open<Semaphore>(path);
  } else {
    try {
      return open<Semaphore>(path);
    } catch (NotFoundException) {
      return (new Semaphore(initialCount, maxCount, path, internal))->makeShared<Semaphore>();
    }
  }
}

int Semaphore::release(int count) { return signal(count, m_maxCount); }
} // namespace desktop::kernel
