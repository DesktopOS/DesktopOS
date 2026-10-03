/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/handle.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/observer.h>
#include <kernel/spinlock.h>
#include <memory>

namespace desktop::kernel {
class Object;
class Thread;
struct WaitBlock;

typedef std::shared_ptr<WaitBlock> WaitBlockRef;

// Watchers of an object's signal. Doubly linked because a registration is removed from the middle
// by whoever releases it, with only the registration to go on.
typedef boost::intrusive::list<Observer, boost::intrusive::base_hook<ObserverHook>> Observers;

struct WaiterTag;

// A wait block's link in its object's waiter list. Intrusive so linking cannot fail: by then a
// counting object's count has been taken, and a failed allocation would lose it.
typedef boost::intrusive::list_base_hook<boost::intrusive::tag<WaiterTag>> WaiterHook;

// A thread's registration in an object's waiter list: one per object per wait, so a thread in
// waitMultiple holds several and the first signalled wakes it.
//
// Owned by the waiting thread; the object's list only borrows it. A block is removed under its
// object's lock, and the owning thread cannot release it without taking that lock, so a block on a
// waiter list is always valid.
struct WaitBlock : public WaiterHook {
  WaitBlock(ObjectRef object, Thread *thread, int number);

  ObjectRef object;
  Thread *thread;
  int number;
  bool signalled;
};

// Threads blocked on an object, oldest first, the order wake delivers in.
typedef boost::intrusive::list<WaitBlock, boost::intrusive::base_hook<WaiterHook>> Waiters;

class Object : private boost::noncopyable {
public:
  // Defers signal deliveries until the source object's lock is released, avoiding
  // nested object locks. Drain iteratively: port notifications may trigger further
  // notifications through an arbitrarily long user-created chain.
  class Notifications : private boost::noncopyable {
  public:
    ~Notifications();

    // Delivers everything collected, including anything collected while delivering. No lock may be
    // held.
    void flush();

    // Takes over a reference to the observer, which the caller must already hold.
    void add(Observer &observer);

  private:
    boost::intrusive::slist<Observer, boost::intrusive::base_hook<QueueHook>,
                            boost::intrusive::cache_last<true>>
        queued_;
  };

  virtual ~Object() = default;

  // Drops one reference, destroying the object with the last.
  //
  // noexcept by design: every intrusive_ptr going out of scope ends here, including inside
  // destructors, so an exception leaving this would terminate. Destroying an object returns memory
  // but can first need a little, so it runs inside a MemoryReserve::Region to succeed when memory
  // has just run out.
  void close() noexcept;

  // The object's type, for a process given a handle by another and with no other way to ask. Pure
  // virtual so a new kind must answer rather than silently reporting kNone.
  virtual ObjectType type() const = 0;

  // Found by boost::intrusive_ptr through ADL, so the snake_case names are required.
  friend void intrusive_ptr_add_ref(Object *p);
  friend void intrusive_ptr_release(Object *p);

  void reference();

  // Takes a reference unless the count has already reached zero, and returns whether it did.
  //
  // For code that finds an object through a raw pointer on a list the object's destructor removes
  // it from. Holding the list's lock keeps the memory valid, since the destructor must take the
  // same lock to unlink, but not the object alive: the last reference may already have been dropped
  // with the destructor waiting for that lock. reference() would then raise the count from zero,
  // and the reference taken would destroy the object a second time when dropped.
  //
  // Adopt the result with boost::intrusive_ptr<T>(object, false).
  bool tryReference();

  bool wait(int64_t timeout = -1);
  static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);

  // Registers a watcher of the signal (which does not consume it), firing it immediately if already
  // signalled.
  //
  // Public, unlike signalling, because objectWaitAsync calls it on objects of unknown type. Whether
  // the object can be waited on at all is checked here for the same reason.
  //
  // The object lock must not be held.
  void observe(Observer &observer);

  friend class Thread;

protected:
  // The object's readiness semantics, fixed at construction.
  enum class Kind {
    // Nothing to wait for. Most objects never become ready.
    kNone,

    // Signalled once and permanently: every waiter wakes and later waits do not block. An exited
    // process or thread, an expired timer.
    kBroadcast,

    // A count of arrivals, each consumed by one waiter. A channel with messages, a port with
    // packets, a semaphore.
    kCounting,

    // A change to a state that is read rather than consumed. Each signal wakes the threads waiting
    // at that moment and offers each watcher one packet, but leaves nothing set: a wait started
    // afterwards blocks until the next change, and a watcher's binding reports again only after
    // another one. A packet therefore means "this changed since the last packet", and the new
    // state must be read elsewhere, after taking the packet.
    //
    // The binding's own claim is the per-watcher record. A change while a packet is still queued
    // adds nothing, since the reader has not yet read; a change after the packet was taken offers a
    // new one. No flag is shared between watchers, so no watcher's read can hide a change from
    // another, and none has to acknowledge anything.
    //
    // Neither of the other kinds fits. A broadcast is signalled once and its registrations finish
    // with the first packet, so a watcher would have to re-register for every change. A counting
    // object counts arrivals, and nothing drains a state, so the count would grow forever and mean
    // nothing. Staying signalled after a change would make every rearm report again, so a watcher
    // would spin.
    kEdge,

    // A set of independent signal bits, each set and cleared explicitly. A watcher names the bits
    // it
    // cares about and is ready while any of them is set, and stays bound across packets, so it
    // reports again after each packet while those bits remain set. Clearing a bit is the consumer's
    // job; nothing clears one by reporting it.
    //
    // Watched only through ports: no thread waits on one directly, so there are never waiters.
    // See Event.
    kBits,
  };

  explicit Object(Kind kind = Kind::kNone, int signal = 0);

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  void signal(int count = 1, int maxCount = INT_MAX);

  // Like signal(), for a caller holding its own lock that delivery must not run under.
  // Channel::send signals the far end through a pointer only its core lock makes safe, so the
  // signal must happen under that lock but delivery cannot.
  void signal(int count, int maxCount, Notifications &pending);

  // Clears the bits in `clear`, then sets those in `set`, for a kBits object, and reports to every
  // watcher that is now ready. Returns the bits afterwards.
  //
  // The variant taking `pending` is for a caller holding its own lock that delivery must not run
  // under, as with signal().
  uint32_t changeBits(uint32_t clear, uint32_t set);
  uint32_t changeBits(uint32_t clear, uint32_t set, Notifications &pending);

  // The bits of a kBits object.
  uint32_t bits();

  // Clears a broadcast object's flag.
  void unsignal();

  // Takes up to max of the signal count and returns how many it took: a wait with no timeout for
  // callers that can use several items at once, taking the lock once.
  //
  // A negative count is the number of blocked waiters and cannot be taken, so this reads the count
  // rather than decrementing and checking.
  int claimSignals(int max);

  Spinlock lock_;

  friend class Observer;

private:
  // signal() for a caller already inside its own critical section on this object. The lock is not
  // recursive, so calling signal() there would deadlock.
  //
  // The object lock must already be held.
  void signalLocked(int count, int maxCount, Notifications &pending);

  // Whether a watcher has anything to see: for a broadcast object, whether it is signalled; for a
  // counting one, whether any count is left over (a negative count is blocked waiters, not
  // something to take).
  //
  // The object lock must already be held.
  bool isSignalledLocked() const;

  // The count a watcher reports: what is left over for a counting object, one for a signalled
  // broadcast object, and the bits for a kBits object.
  //
  // The object lock must already be held.
  uint64_t signalCountLocked() const;

  // Whether a watcher has anything to see. isSignalledLocked, except that a kBits object is ready
  // for a watcher only while a bit in its mask is set.
  //
  // The object lock must already be held.
  bool isReadyForLocked(const Observer &observer) const;

  // The object lock must already be held.
  void wake(int count, Notifications &pending);

  const Kind kind_;
  std::atomic<int> refCount_;
  int signal_;
  Waiters waiters_;

  // Watchers, kept separately from waiters: waking a thread is a lock-free handshake on its state
  // word, while firing a watcher is a splice. Separate lists also keep the thread wake path as fast
  // as it was, since it never walks watchers.
  Observers observers_;
};
} // namespace desktop::kernel
