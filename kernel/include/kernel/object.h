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

// What watches an object's signal. Doubly linked because a registration is taken out of the middle
// of it by whoever gives that binding up, with nothing but the registration itself to name it.
typedef boost::intrusive::list<Observer, boost::intrusive::base_hook<ObserverHook>> Observers;

struct WaiterTag;

// A block's place in the waiter list of the object it is queued on. Intrusive because linking one
// in must not be able to fail: by then a counting object's count has already been taken, and an
// allocation that threw there would lose that count for good.
typedef boost::intrusive::list_base_hook<boost::intrusive::tag<WaiterTag>> WaiterHook;

// What a thread waiting on an object is registered in its waiter list as. One per object per wait,
// so a thread inside waitMultiple holds several and the first to be signalled wakes it.
//
// The waiting thread owns these; an object's list below only borrows. A block is taken off its
// object under that object's lock, and the thread that owns it cannot reach the point where it lets
// go without taking the same lock -- so a block on a waiter list is one that is still there.
struct WaitBlock : public WaiterHook {
  WaitBlock(ObjectRef object, Thread *thread, int number);

  ObjectRef object;
  Thread *thread;
  int number;
  bool signalled;
};

// The threads blocked on an object, oldest first, which is the order wake hands the signal out in.
typedef boost::intrusive::list<WaitBlock, boost::intrusive::base_hook<WaiterHook>> Waiters;

class Object : private boost::noncopyable {
public:
  // The deliveries a signal produced, carried out of the critical section that produced them.
  //
  // Object::lock_ is taken on arbitrary objects by waitMultiple, and a port is an object like any
  // other -- so delivering to one from inside a signal would be an object lock taken inside another
  // object lock, in the order the binding happened to be made. A port bound to a port whose binding
  // runs the other way is then two processors each holding what the other is waiting for. Nothing
  // here is delivered until the lock that produced it has been let go, which is the discipline
  // Port::send already keeps with its ring, and it leaves one rule to remember: no object's lock is
  // ever held while another object's lock is taken.
  //
  // A queue drained by a loop rather than by recursion, because delivering to a port signals that
  // port, which can fire that port's own observers. A chain of bindings is as long as user space
  // made it, and a recursion that deep is a kernel stack that ran out.
  class Notifications : private boost::noncopyable {
  public:
    ~Notifications();

    // Delivers everything collected, and everything collected by delivering it. No lock may be
    // held.
    void flush();

    // Takes over a reference to the observer, which whoever adds it must already hold.
    void add(Observer &observer);

  private:
    boost::intrusive::slist<Observer, boost::intrusive::base_hook<QueueHook>,
                            boost::intrusive::cache_last<true>>
        queued_;
  };

  virtual ~Object() = default;
  void close();

  // What this is, for a receiver that was handed a handle to it by another process and has no other
  // way to ask. Pure rather than answering kNone by default, so that a kind added later is one the
  // compiler asks about rather than one that quietly reports being nothing.
  virtual ObjectType type() const = 0;

  // Named by boost::intrusive_ptr, which finds them by ADL. The spelling is an
  // interface with boost rather than a style choice, so it stays snake_case.
  friend void intrusive_ptr_add_ref(Object *p);
  friend void intrusive_ptr_release(Object *p);

  void reference();
  bool wait(int64_t timeout = -1);
  static int waitMultiple(int number, ObjectRef objects[], int64_t timeout = -1);

  // Registers something that watches the signal rather than taking it, and fires it at once if
  // there is already something to see.
  //
  // Public where signalling is not, because this is what objectWaitAsync does to an object it was
  // handed without being told what kind it is. Whether the object can be waited on at all is asked
  // here rather than there for the same reason.
  //
  // The object lock must not be held.
  void observe(Observer &observer);

  friend class Thread;

protected:
  // What kind of readiness this object has, decided when it is built and never after.
  enum class Kind {
    // Nothing to wait for. Most objects are a handle to something and never become ready at all.
    kNone,

    // Signalled once and then signalled for good: every waiter wakes, and a wait made afterwards
    // does not block. A process or a thread that has ended, a timer that has expired.
    kBroadcast,

    // A count of arrivals, one of which each waiter takes. A channel holding messages, a port
    // holding packets, a semaphore.
    kCounting,

    // A state that changes, and that is read rather than taken. Every waiter and every watcher is
    // told each time it moves, and no one of them consumes the telling: what a packet from one of
    // these means is "this is not what it was", and the answer to what it is now is somewhere else.
    //
    // Neither of the two above says that. A broadcast is signalled once and for good, and its
    // registrations are finished with the packet that reports it, so a state that moves twice needs
    // a watcher to register twice. A counting one is arrivals, and nothing drains a state -- the
    // count would climb for as long as the system ran and mean nothing when it got there.
    kLevel,
  };

  explicit Object(Kind kind = Kind::kNone, int signal = 0);

  template <typename T = Object> boost::intrusive_ptr<T> makeShared() {
    return boost::intrusive_ptr<T>(static_cast<T *>(this));
  }

  void signal(int count = 1, int maxCount = INT_MAX);

  // The same, for a caller holding a lock of its own that the delivery must not run inside.
  // Channel::send is the one: it signals the far end through a bare pointer that only its core lock
  // makes safe to follow, so the signal has to happen in there and the delivery cannot.
  void signal(int count, int maxCount, Notifications &pending);

  // Clears the flag of a broadcast or a level object. A level that has been read is a level nothing
  // is owed a packet about, which is what makes this worth having on one.
  void unsignal();

  // Takes up to max of what is signalled, and says how much it took. The counting form of a wait
  // with no timeout: a caller that can use several of whatever the count stands for asks once
  // rather than once per item, paying for the lock a single time.
  //
  // A count below zero is the waiters blocked on this and is never anybody's to take, which is why
  // this reads the count rather than decrementing and seeing where it landed.
  int claimSignals(int max);

  Spinlock lock_;

  friend class Observer;

private:
  // What signal() does once it holds the lock, for a caller that is already inside its own critical
  // section on this object. The lock is not recursive, so reaching signal() from in there spins on
  // a lock this processor is holding and never comes back.
  //
  // The object lock must already be held.
  void signalLocked(int count, int maxCount, Notifications &pending);

  // Whether there is something for a watcher to see. For a broadcast object that is the whole of
  // the question, since it is signalled or it is not; for a counting one it is whether anything is
  // left over, because a count below zero is the waiters blocked on it rather than anything to
  // take.
  //
  // The object lock must already be held.
  bool isSignalledLocked() const;

  // What a watcher reports as the count: what is left over for a counting object, and one for a
  // broadcast object, which has no count and is simply signalled.
  //
  // The object lock must already be held.
  uint64_t signalCountLocked() const;

  // The object lock must already be held.
  void wake(int count, Notifications &pending);

  const Kind kind_;
  std::atomic<int> refCount_;
  int signal_;
  Waiters waiters_;

  // Watchers, kept apart from the waiters above because the two have nothing in common at the point
  // of use: waking a thread is a lock-free handshake on a state word that must touch nothing else,
  // and firing a watcher is a splice. Keeping them in separate containers is also what leaves the
  // thread path exactly as quick as it was, since it walks its list until its count is spent and
  // never sees one of these.
  Observers observers_;
};
} // namespace desktop::kernel
