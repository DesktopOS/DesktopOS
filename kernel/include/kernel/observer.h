/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Observer class
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/port.h>
#include <base/system/systemcall.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive/slist.hpp>
#include <boost/intrusive_ptr.hpp>
#include <kernel/account.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {
class Object;
class Observer;
class Port;

typedef boost::intrusive_ptr<Object> ObjectRef;
typedef boost::intrusive_ptr<Observer> ObserverRef;
typedef boost::intrusive_ptr<Port> PortRef;

struct ObserverTag;
struct QueueTag;
struct HandleTag;

// The source object's registration list, protected by that object's lock. Doubly linked because a
// registration is removed from the middle by whoever releases the binding, with only the
// registration itself to go on.
typedef boost::intrusive::list_base_hook<boost::intrusive::tag<ObserverTag>> ObserverHook;

// The delivery queue. An observer is on at most one at a time (the list a signal collects into
// while the source's lock is held, then the port's queue), so one hook serves both.
typedef boost::intrusive::slist_base_hook<boost::intrusive::tag<QueueTag>> QueueHook;

// The bindings made through one handle, held by its table entry. A binding belongs to the handle,
// not the process, because it holds the object it watches: if it outlived a closed handle, a
// channel end's peer would never learn the other side had gone. Closing the handle cancels the
// binding, and canceling (not destruction, which waits on a final packet that may never be read)
// releases the source.
typedef boost::intrusive::slist_base_hook<boost::intrusive::tag<HandleTag>> HandleHook;

// Watches an object's signals on behalf of a port, and holds the packet it delivers when it fires.
//
// The packet is stored here rather than in the port, so firing cannot fail: the storage was
// allocated with the binding, and delivery is a flag and a splice with nothing to allocate. Only
// ring slots can run out on a port, and kernel packets do not use them.
//
// Reference counted like Object because it has three owners (its source's registration list, the
// queue it is on, and the handle it was made through), each reached under a different lock.
class Observer : public ObserverHook,
                 public QueueHook,
                 public HandleHook,
                 private boost::noncopyable {
public:
  // `mask` is the signals the binding watches and `options` its kWaitOnce and kWaitEdge flags (see
  // common-include/base/system/object.h).
  Observer(ObjectRef object, PortRef port, uintptr_t key, uint32_t mask, uint32_t options = 0);
  ~Observer();

  // Found by boost::intrusive_ptr through ADL, so the snake_case names are required.
  friend void intrusive_ptr_add_ref(Observer *p);
  friend void intrusive_ptr_release(Observer *p);

  void reference();
  void close();

  // The kernel memory this binding holds, charged to the process that made it. Set before the
  // binding is registered anywhere.
  KernelCharge &kernelCharge() { return charge_; }

  // Claims the right to deliver, or fails if a packet is already on its way. The exchange makes a
  // second signal while a packet is queued a no-op, rather than linking one hook into two lists.
  bool claim();

  // Called once the packet has been delivered, making this deliverable again. Must follow the
  // unlink from the queue, so the next claimer finds a free hook.
  void release();

  // Re-offers the source after delivery, which is what makes a level binding level-triggered:
  // nothing will change again for messages already queued when the packet was sent, so a consumer
  // that drained only some of them would never hear about the rest. An edge binding waits for the
  // next rise instead, and a one-shot binding is already finished.
  //
  // No lock may be held; this takes the source's.
  void rearm();

  // Releases the binding: removes it from its source and sends one last packet, so whoever waits on
  // this key is told the source will not report again.
  //
  // The caller must hold a reference, since this drops the source's. The watched object is released
  // here, not at destruction: the last packet may never be read (a program may close a handle and
  // stop running its loop, and a dying process reads nothing), so holding the source until then
  // could hold it forever, and a channel end's peer would never learn the other side had gone.
  //
  // No lock may be held; this takes the source's.
  void cancel(SystemCallError reason);

  // Like cancel, without the last packet, for a caller that asked for the binding back and so
  // already knows. When this returns true nothing is queued, so the caller can release anything it
  // held for this key at once.
  //
  // Returns false if a packet was already on its way, which cannot be recalled: the binding is
  // still removed from its source, but that packet will still arrive.
  //
  // No lock may be held; this takes the source's.
  bool detach();

  // Whether this is the binding identified by an object, port and key, as objectWaitCancel
  // identifies one.
  bool matches(const Object *source, const Port *target, uintptr_t value) const;

  // The watched object, until the binding is released. Use source() rather than reading it
  // directly, since releasing can happen on another processor.
  ObjectRef object;

  PortRef port;
  uintptr_t key;

  // The signals this binding watches, and its kWaitOnce and kWaitEdge flags. Fixed when the binding
  // is made.
  const uint32_t mask;
  const uint32_t options;

  // The packet's status: success when the source became ready, kCanceled for the last packet of a
  // released binding, so a waiter can release what it held for this key.
  SystemCallError status;

  // What the packet reports (see PortPacket::signal): the watched signals that fired it, all of the
  // source's signals, and its count, when this last fired. Set under the source's lock when the
  // packet is claimed, and zeroed for a cancellation's last packet.
  uint32_t trigger;
  uint32_t observed;
  uint64_t count;

  // Set when the binding is released, under the source's lock, so neither a concurrent rearm nor an
  // observe that comes after the release registers it with a source it was removed from. Atomic
  // because rearm reads it before taking any lock.
  std::atomic<bool> canceled;

  // A reference to the watched object, or null once released. A reference rather than a pointer
  // because callers go on to take the object's lock, and the object must stay alive until then.
  ObjectRef source() const;

  // Whether `candidate` is the watched object, checked without taking a reference: a caller holding
  // the handle table's lock must not risk dropping the last one.
  bool watches(const Object *candidate) const;

private:
  // Removes the binding from its source and releases the source. The caller must hold a reference,
  // since this drops the source's.
  void detachFromSource();

  // Protects `object` only, and nothing is taken while holding it. A leaf lock, so the source can
  // be read anywhere without ordering this against object locks.
  mutable Spinlock sourceLock_{"observer source"};

  std::atomic<int> refCount_;
  KernelCharge charge_;
  std::atomic<bool> queued_;
};

// The bindings one handle made, kept in its table entry so closing the handle releases them.
typedef boost::intrusive::slist<Observer, boost::intrusive::base_hook<HandleHook>,
                                boost::intrusive::cache_last<true>>
    Bindings;
} // namespace desktop::kernel
