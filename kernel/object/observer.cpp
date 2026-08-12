/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Observer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/observer.h>
#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

Observer::Observer(ObjectRef object, PortRef port, uintptr_t key)
    : object(std::move(object)), port(std::move(port)), key(key), status(SystemCallError::kSuccess),
      count(0), cancelled(false), refCount_(0), queued_(false) {}

Observer::~Observer() = default;

void intrusive_ptr_add_ref(Observer *observer) { observer->reference(); }

void intrusive_ptr_release(Observer *observer) { observer->close(); }

void Observer::reference() { ++refCount_; }

void Observer::close() {
  int newRefCount = --refCount_;
  if (!newRefCount) {
    delete this;
  } else if (newRefCount < 0) {
    panic("Observer closed when there are no outstanding references");
  }
}

bool Observer::claim() {
  bool expected = false;
  return queued_.compare_exchange_strong(expected, true, std::memory_order_acquire);
}

void Observer::release() { queued_.store(false, std::memory_order_release); }

void Observer::rearm() {
  Object::Notifications pending;

  {
    Lock::Region lock(object->lock_);

    // Off its source already, which is either a broadcast source that has said the one thing it had
    // to say, or a binding somebody gave up. Either way there is nothing left to offer.
    if (cancelled || !ObserverHook::is_linked()) {
      return;
    }

    if (object->isSignalledLocked() && claim()) {
      count = object->signalCountLocked();
      reference();
      pending.add(*this);
    }
  }

  pending.flush();
}
} // namespace desktop::kernel
