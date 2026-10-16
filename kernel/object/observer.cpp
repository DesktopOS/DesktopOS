/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Observer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/observer.h>
#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

Observer::Observer(ObjectRef object, PortRef port, uintptr_t key, uint32_t mask, uint32_t options)
    : object(std::move(object)), port(std::move(port)), key(key), mask(mask), options(options),
      status(SystemCallError::kSuccess), trigger(0), observed(0), count(0), cancelled(false),
      refCount_(0), queued_(false) {}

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
  // Only a level binding is offered again for what is already set.
  if (options & (kWaitEdge | kWaitOnce)) {
    return;
  }

  // Checked before reading the source: cancelling releases the source, and this flag is the only
  // state readable without the source's lock.
  if (cancelled.load(std::memory_order_acquire)) {
    return;
  }

  // Hold a reference for the rest of this, which makes taking the lock below safe: a binding
  // released on another processor between the two reads has already dropped its source.
  auto watched = source();
  if (!watched) {
    return;
  }

  Object::Notifications pending;

  {
    Spinlock::Region lock(watched->lock_);

    // Already removed from its source: the binding was released concurrently. Nothing left to
    // offer.
    if (cancelled.load(std::memory_order_relaxed) || !ObserverHook::is_linked()) {
      return;
    }

    auto ready = watched->signals_ & mask;
    if (ready && claim()) {
      watched->recordLocked(*this, ready);
      reference();
      pending.add(*this);
    }
  }

  pending.flush();
}

void Observer::detachFromSource() {
  // Removed under the leaf lock and kept alive until the end of this function. Releasing the source
  // here rather than in the destructor is what makes closing a handle sufficient: the last packet
  // may never be read (a program may stop running its loop, and a dying process reads nothing), so
  // a source held until then could be held forever.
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

  // Claiming reveals whether a packet is already queued, and holding the claim prevents one being
  // queued later: nothing else can deliver while it is held, and it is never returned because the
  // binding is over.
  return claim();
}

void Observer::cancel(SystemCallError reason) {
  // Keep a reference, since what follows drops the source's and this must survive to report it.
  ObserverRef self(this);
  Object::Notifications pending;

  detachFromSource();

  // Set whether or not a packet can be claimed below. A queued packet reads its status when taken,
  // so the waiter learns of the cancellation either way.
  status = reason;

  if (claim()) {
    trigger = 0;
    observed = 0;
    count = 0;
    reference();
    pending.add(*this);
  }

  pending.flush();
}

bool Observer::matches(const Object *watched, const Port *target, uintptr_t value) const {
  return watches(watched) && (port.get() == target) && (key == value);
}
} // namespace desktop::kernel
