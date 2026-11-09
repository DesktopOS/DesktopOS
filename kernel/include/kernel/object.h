/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/account.h>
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

  // Fills in the part of objectInfo's result particular to this type. The caller has already
  // zeroed `info` and filled in what every object has, so a type with nothing more to say keeps
  // this default.
  virtual void fillInfo(ObjectInfo &info) { (void)info; }

  // A handle to this object came into being or ended, with the rights it carries: installed by a
  // creating call or a duplicate, given new rights by handleReplace (an open with the new rights,
  // then a close with the old), or closed, whether from a table or while it travelled in an unread
  // message. Moving a handle between a table and a message is neither.
  //
  // For an object that reports when programs stop holding it, as a pager-backed pageset does. No
  // lock is held, so an override may change signals and deliver.
  virtual void handleOpened(HandleRights rights) { (void)rights; }
  virtual void handleClosed(HandleRights rights) { (void)rights; }

  // The number naming this object for as long as it exists, never given to another object. Two
  // handles name the same object exactly when their objects' IDs are equal.
  //
  // Processes and threads take theirs at creation, and their process and thread IDs are this
  // number. Any other object takes one the first time something asks, so objects nobody inspects (a
  // pager request for every faulted run of pages) do not use up the numbers process IDs come from,
  // which libc narrows to a 32-bit pid_t.
  uint64_t id() {
    auto value = id_.load(std::memory_order_relaxed);
    return (value != kNoId) ? value : assignId();
  }

  // The next number from the counter id() draws from, for an object taking its ID at creation.
  static uint64_t allocateId();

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

  // Waits for the object on the calling thread, as its Wait discipline describes. Only for objects
  // a kernel thread can wait on; programs wait through ports.
  bool wait(int64_t timeout = -1);
  static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);

  // Registers a watcher of the signals (which does not consume them), firing it immediately if a
  // level watcher's signals are already set. Does nothing for a watcher already released.
  //
  // Public, unlike signalling, because objectWaitAsync calls it on objects of unknown type, after
  // checking the watcher's mask against supportedSignals.
  //
  // The object lock must not be held.
  void observe(Observer &observer);

  // The signals this object can raise, fixed at construction. Zero for an object nothing can watch.
  uint32_t supportedSignals() const { return supported_; }

  // The signals now. Stale as soon as it returns, as any read of shared state is.
  uint32_t signals();

  // The kernel memory this object holds, charged to the process whose system call created it; empty
  // for objects the kernel makes for itself. Set by the creating call before any handle names the
  // object, so it needs no lock then; a pageset's moves with its pages, under ChargeLock. See
  // "Kernel memory charges" in kernel/memory/memory.md.
  KernelCharge &kernelCharge() { return charge_; }

  friend class Thread;

protected:
  // How a kernel thread waits on the object, fixed at construction. Independent of the signals,
  // which are what watchers see: a counting object's kSignalReady follows its count, and a
  // signalled object's kSignalReady is its flag, so watchers and waiters agree.
  enum class Wait {
    // No thread waits on it. It is watched only through ports, if it has signals at all.
    kNone,

    // Signalled once and stays so until unsignalled: every waiter wakes and later waits do not
    // block. kSignalReady is the flag. An exited process or thread, an expired timer.
    kSignalled,

    // A count of arrivals, each consumed by one waiter. kSignalReady is set while the count left
    // after waiters take their share is positive, so a watcher never hears of an arrival a blocked
    // thread already took. A port with packets, an interrupt, a semaphore.
    kCounting,
  };

  // What id_ holds until an ID is assigned. Not zero, which is the kernel's own process ID.
  static constexpr uint64_t kNoId = ~uint64_t{0};

  // `supported` is every signal the object can raise and `initial` those set at creation. `count`
  // is a counting object's initial count. `id` is the object's ID for one that takes it at creation
  // (from allocateId), or kNoId for one id() assigns when first asked.
  Object(Wait wait = Wait::kNone, uint32_t supported = 0, uint32_t initial = 0, int count = 0,
         uint64_t id = kNoId);

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  // Adds to a counting object's count, or sets a signalled object's flag (count must be 1), waking
  // waiters and reporting to watchers.
  void signal(int count = 1, int maxCount = INT_MAX);

  // Like signal(), for a caller holding its own lock that delivery must not run under.
  void signal(int count, int maxCount, Notifications &pending);

  // Clears a signalled object's flag.
  void unsignal();

  // signal() and unsignal() for a caller already inside its own critical section on this object, as
  // Timer is so that whether to signal and the signal itself cannot be separated. The lock is not
  // recursive, so calling signal() there would deadlock.
  //
  // The object lock must already be held.
  void signalLocked(int count, int maxCount, Notifications &pending);
  void unsignalLocked();

  // Clears the signals in `clear`, then sets those in `set`, and reports to every watcher that is
  // now owed a packet. Returns the signals afterwards. Not for the kSignalReady of a counting or
  // signalled object, which follows its count or flag.
  //
  // The variant taking `pending` is for a caller holding its own lock that delivery must not run
  // under, as with signal(). The one taking `count` also replaces what packets report as the count,
  // for an object whose count is not a Wait count (a channel's queued messages).
  uint32_t changeSignals(uint32_t clear, uint32_t set);
  uint32_t changeSignals(uint32_t clear, uint32_t set, Notifications &pending);
  uint32_t changeSignals(uint32_t clear, uint32_t set, uint64_t count, Notifications &pending);

  // changeSignals for a caller already inside its own critical section on this object, as Pressure
  // is so the level it reads and the bit it sets cannot be overtaken by another change.
  //
  // The object lock must already be held.
  uint32_t changeSignalsLocked(uint32_t clear, uint32_t set, Notifications &pending);

  // The signals, for a caller already inside its own critical section on this object.
  //
  // The object lock must already be held.
  uint32_t signalsLocked() const { return signals_; }

  // Takes up to max of the count and returns how many it took: a wait with no timeout for callers
  // that can use several items at once, taking the lock once.
  //
  // A negative count is the number of blocked waiters and cannot be taken, so this reads the count
  // rather than decrementing and checking.
  int claimSignals(int max);

  Spinlock lock_{"object"};

  friend class Observer;

private:
  // Makes a counting object's kSignalReady match its count, after anything changed the count.
  //
  // The object lock must already be held.
  void syncReadyLocked();

  // The count packets report: what is left over for a counting object, the count a type set through
  // changeSignals for an object no thread waits on, and zero for a signalled object.
  //
  // The object lock must already be held.
  uint64_t reportedCountLocked() const;

  // The signals a watcher is owed a packet for after the signals changed from `before`: for a level
  // watcher, its signals that are set, and for an edge watcher, those that rose.
  //
  // The object lock must already be held.
  uint32_t triggerForLocked(const Observer &observer, uint32_t before) const;

  // Records what a packet reports in a watcher that has just been claimed.
  //
  // The object lock must already be held.
  void recordLocked(Observer &observer, uint32_t trigger) const;

  // Offers every watcher the packet it is owed now that the signals changed from `before`.
  //
  // The object lock must already be held.
  void notifyLocked(uint32_t before, Notifications &pending);

  // Wakes up to `count` blocked threads, oldest first.
  //
  // The object lock must already be held.
  void wake(int count);

  KernelCharge charge_;

  // id()'s first call on an object that took no ID at creation. Two racing callers both draw a
  // number, and the one that loses the exchange returns the winner's, so every caller agrees.
  uint64_t assignId();

  const Wait wait_;
  const uint32_t supported_;
  std::atomic<int> refCount_;
  std::atomic<uint64_t> id_;
  uint32_t signals_;

  // A counting object's count, negative when it is the number of blocked waiters. For an object no
  // thread waits on, what packets report as the count.
  int64_t count_;

  Waiters waiters_;

  // Watchers, kept separately from waiters: waking a thread is a lock-free handshake on its state
  // word, while firing a watcher is a splice. Separate lists also keep the thread wake path as fast
  // as it was, since it never walks watchers.
  Observers observers_;
};
} // namespace desktop::kernel
