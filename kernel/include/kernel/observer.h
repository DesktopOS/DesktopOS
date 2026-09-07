/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The source's registration list, held under that object's lock. Doubly linked because a
// registration is taken out of the middle of it by whoever gives the binding up, and there is no
// iterator to hand at that point -- only the registration itself.
typedef boost::intrusive::list_base_hook<boost::intrusive::tag<ObserverTag>> ObserverHook;

// The delivery queue. An observer is on exactly one at a time -- the list a signal is collecting
// into while the source's lock is still held, and then the port's -- so one hook serves both, and
// both are walked front to back and never from the middle.
typedef boost::intrusive::slist_base_hook<boost::intrusive::tag<QueueTag>> QueueHook;

// The bindings made through one handle, held by that handle's table entry. A binding belongs to the
// handle it was made through rather than to the process, because it holds what it watches: one kept
// alive by a handle the process has already closed would be a channel end whose peer is never told
// the far side has gone. Closing the handle cancels it, and cancelling is what lets the source go
// -- not the binding being destroyed, which waits on a last packet that may never be read.
typedef boost::intrusive::slist_base_hook<boost::intrusive::tag<HandleTag>> HandleHook;

// A registration that watches an object's signal on behalf of a port, and the packet it will
// deliver when it fires.
//
// The packet lives here rather than in the port, and that is what makes firing incapable of
// failing: the storage was paid for when the binding was made, so delivery is a flag and a splice
// with nothing to allocate and nothing to run out of. What a port can exhaust is ring slots, and
// nothing the kernel produces goes through them.
//
// It is reference counted for the reason Object is: it is owned from more than one place at once --
// its source's registration list, the queue it is waiting on, and the handle it was made through --
// and each of those is reached under a different lock, so no one of them can be the owner.
class Observer : public ObserverHook,
                 public QueueHook,
                 public HandleHook,
                 private boost::noncopyable {
public:
  Observer(ObjectRef object, PortRef port, uintptr_t key);
  ~Observer();

  // Named by boost::intrusive_ptr, which finds them by ADL. The spelling is an interface with boost
  // rather than a style choice, so it stays snake_case.
  friend void intrusive_ptr_add_ref(Observer *p);
  friend void intrusive_ptr_release(Observer *p);

  void reference();
  void close();

  // Claims the right to deliver, or fails because a packet of this one is already on its way. The
  // exchange is what makes a second signal arriving while a packet is still queued do nothing,
  // rather than link one hook into a second list and corrupt both.
  bool claim();

  // Given back once the packet really has been delivered, which is the only thing that can make
  // this deliverable again. It must follow the unlink from the queue it was on, so that whoever
  // claims next finds a hook nobody is holding.
  void release();

  // Offers the source again, having just delivered. This is what makes a counting source a level
  // rather than an edge: nothing is going to signal again for messages that were already queued
  // when the last packet was sent, so a consumer that drained only part of what was there would
  // never hear about the rest.
  //
  // No lock may be held. It takes the source's.
  void rearm();

  // Gives the binding up: takes it off its source and says so with one last packet, so that whoever
  // is waiting on this key is told rather than left holding something for a source that will never
  // report again.
  //
  // The caller must hold a reference, since this drops the one the source held. **What is watched
  // is let go here**, and not when this is destroyed: the last packet may never be read -- a
  // program that closes a handle and then stops running its loop never takes it, and a process
  // being torn down has nobody left to -- so a source held until then is a source held forever.
  // That is what would leave a channel end whose peer is never told the far side has gone.
  //
  // No lock may be held. It takes the source's.
  void cancel(SystemCallError reason);

  // The same without the last packet, for whoever asked for the binding back and therefore already
  // knows. Nothing is queued, so a caller that gets true here can let go of anything it was holding
  // for this key at once.
  //
  // False when a packet was already on its way, which nothing can recall: the binding is still
  // taken off its source, but that packet is still coming.
  //
  // No lock may be held. It takes the source's.
  bool detach();

  // Whether this is the binding named by an object, a port and a key together, which is how
  // objectWaitCancel names one.
  bool matches(const Object *source, const Port *target, uintptr_t value) const;

  // What is watched, until the binding is given up. Read through source() rather than directly,
  // because giving up is what lets go of it and that can happen on another processor.
  ObjectRef object;

  PortRef port;
  uintptr_t key;

  // What the packet says happened. Success for a source that became ready, and kCanceled for the
  // last packet of a binding that was given up -- which is what lets a waiter let go of whatever it
  // was holding for this key instead of waiting for a packet nobody is going to send.
  SystemCallError status;

  // What the source's count was when this last fired, carried into the packet as a hint. It is set
  // under the source's lock by whoever fires this.
  uint64_t count;

  // Set by whoever gives the binding up, so that a rearm racing with it does not offer a finished
  // registration a source it has been taken off. Atomic because rearm reads it before it has any
  // lock to read it under.
  std::atomic<bool> cancelled;

  // A reference to what is watched, or nothing once the binding has been given up. A reference
  // rather than a pointer, because what a caller does next is take that object's lock, and an
  // object that stopped being this one's between the read and the lock would be one nothing was
  // keeping alive.
  ObjectRef source() const;

  // Whether that is this object, asked without taking a reference: a caller holding the handle
  // table's lock cannot afford to be the one that drops the last one.
  bool watches(const Object *candidate) const;

private:
  // Takes the binding off whatever it was watching and lets go of it. The caller must hold a
  // reference, since this drops the one the source held.
  void detachFromSource();

  // Guards `object` alone, and nothing is ever taken while it is held. A leaf, so that reading the
  // source can happen anywhere without ordering this against the object locks it hands out.
  mutable Spinlock sourceLock_;

  std::atomic<int> refCount_;
  std::atomic<bool> queued_;
};

// The bindings one handle made. Kept in the handle's table entry, so that closing the handle is
// what takes them back.
typedef boost::intrusive::slist<Observer, boost::intrusive::base_hook<HandleHook>,
                                boost::intrusive::cache_last<true>>
    Bindings;
} // namespace desktop::kernel
