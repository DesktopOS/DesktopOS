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

ObjectRef Observer::source() const {
  Spinlock::Region lock(sourceLock_);
  return object;
}

bool Observer::watches(const Object *candidate) const {
  Spinlock::Region lock(sourceLock_);
  return object.get() == candidate;
}

void Observer::rearm() {
  // Read before the source is, because cancelling is what lets go of the source and this is the
  // only thing said about it that does not need the source's lock to read.
  if (cancelled.load(std::memory_order_acquire)) {
    return;
  }

  // Held for the rest of this, which is what makes it safe to take the lock below: a binding given
  // up on another processor between the two reads has already let go of what it watched.
  auto watched = source();
  if (!watched) {
    return;
  }

  Object::Notifications pending;

  {
    Spinlock::Region lock(watched->lock_);

    // Off its source already, which is either a broadcast source that has said the one thing it had
    // to say, or a binding somebody gave up while this was being asked. Either way there is nothing
    // left to offer.
    if (cancelled.load(std::memory_order_relaxed) || !ObserverHook::is_linked()) {
      return;
    }

    if (watched->isSignalledLocked() && claim()) {
      count = watched->signalCountLocked();
      reference();
      pending.add(*this);
    }
  }

  pending.flush();
}

void Observer::detachFromSource() {
  // Taken out from under the leaf lock and kept alive for the rest of this. Letting go here rather
  // than in the destructor is what makes closing a handle enough: the last packet this queues may
  // never be read -- a program that stops running its loop never takes it, and a process being torn
  // down has nobody left to -- and a source held until then is a source held forever.
  ObjectRef watched;

  {
    Spinlock::Region lock(sourceLock_);
    watched.swap(object);
  }

  if (!watched) {
    return;
  }

  Spinlock::Region lock(watched->lock_);
  cancelled.store(true, std::memory_order_release);

  if (ObserverHook::is_linked()) {
    watched->observers_.erase(Observers::s_iterator_to(*this));
    close();
  }
}

bool Observer::detach() {
  ObserverRef self(this);
  detachFromSource();

  // Claiming is how this finds out whether a packet is already queued, and holding the claim is
  // what stops one being queued after it: nothing else can deliver while this holds it, and it is
  // never given back, because the binding is over.
  return claim();
}

void Observer::cancel(SystemCallError reason) {
  // A reference of its own, because what follows drops the one the source held and this must still
  // be here afterwards to say so.
  ObserverRef self(this);
  Object::Notifications pending;

  detachFromSource();

  // Set whether or not a packet can be claimed below. A packet already queued has not been read
  // yet, and what it says is read off this when it is taken, so the news reaches the waiter either
  // way rather than only when there is room to say it twice.
  status = reason;

  if (claim()) {
    reference();
    pending.add(*this);
  }

  pending.flush();
}

bool Observer::matches(const Object *watched, const Port *target, uintptr_t value) const {
  return watches(watched) && (port.get() == target) && (key == value);
}
} // namespace desktop::kernel
