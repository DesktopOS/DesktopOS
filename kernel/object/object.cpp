/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/port.h>
#include <list>

namespace desktop::kernel {

Object::Object(Kind kind, int signal) : kind_(kind), refCount_(0), signal_(signal) {
  if (signal < 0) {
    throw InvalidParameterException();
  }
}

void Object::close() noexcept {
  int newRefCount = --refCount_;
  if (newRefCount > 0) {
    return;
  }

  if (newRefCount < 0) {
    panic("Object closed when there are no outstanding references");
  }

  MemoryReserve::Region reserve;

  try {
    delete this;
  } catch (const std::exception &e) {
    // Nobody to report a failure to and nothing to report it as: the object is half destroyed, and
    // the caller is a pointer going out of scope. Named rather than left to the terminate handler,
    // which says what was thrown and not where from.
    DbgPrintf("An object's destructor threw: %s", e.what());
    panic("An object could not be destroyed");
  } catch (...) {
    panic("An object could not be destroyed");
  }
}

void intrusive_ptr_add_ref(Object *object) { object->reference(); }

void intrusive_ptr_release(Object *object) { object->close(); }

void Object::reference() { ++refCount_; }

void Object::signal(int count, int maxCount) {
  Notifications pending;
  signal(count, maxCount, pending);

  // Outside the lock the signal was taken under, which is the whole point of collecting them.
  pending.flush();
}

void Object::signal(int count, int maxCount, Notifications &pending) {
  if (kind_ == Kind::kNone) {
    throw InvalidOperationException();
  }

  Spinlock::Region lock(lock_);
  signalLocked(count, maxCount, pending);
}

// Object lock must already be held when calling this function!
void Object::signalLocked(int count, int maxCount, Notifications &pending) {
  // A broadcast object wakes every waiter, and a wait made afterwards succeeds without blocking. A
  // signal of 1 represents a signalled object, and 0 represents non-signalled.
  if (kind_ == Kind::kBroadcast) {
    if (count != 1) {
      throw InvalidParameterException();
    }

    signal_ = 1;
    wake(INT_MAX, pending);
    return;
  }

  // A level wakes everything and keeps its watchers, because what moved is a state rather than an
  // arrival: nobody takes it, and the next move has the same everybody to tell.
  if (kind_ == Kind::kLevel) {
    if (count != 1) {
      throw InvalidParameterException();
    }

    signal_ = 1;
    wake(INT_MAX, pending);
    return;
  }

  // A counting object wakes up to as many waiters as specified by count, and raises the count by
  // count as well. The sum is taken in sixty-four bits, so a count large enough to overflow it is
  // refused by the comparison rather than wrapping past it.
  int64_t updated = static_cast<int64_t>(signal_) + count;
  if ((count < 1) || (updated > maxCount)) {
    throw InvalidParameterException();
  }

  // A signal count below zero is the number of blocked waiters, since only a wait that took it
  // below zero blocked. Those are the ones there is now something for, and any count past them
  // raises the signal instead of waking anybody.
  int woken = static_cast<int>(std::min<int64_t>(count, std::max(-signal_, 0)));

  signal_ = static_cast<int>(updated);
  wake(woken, pending);
}

// Object lock must already be held when calling this function!
bool Object::isSignalledLocked() const {
  if (kind_ == Kind::kBroadcast || kind_ == Kind::kLevel) {
    return signal_ != 0;
  }

  return signal_ > 0;
}

// Object lock must already be held when calling this function!
uint64_t Object::signalCountLocked() const {
  if (kind_ == Kind::kBroadcast || kind_ == Kind::kLevel) {
    return 1;
  }

  return static_cast<uint64_t>(std::max(signal_, 0));
}

int Object::claimSignals(int max) {
  assert(max >= 0);

  Spinlock::Region lock(lock_);
  int taken = std::min(max, std::max(signal_, 0));
  signal_ -= taken;
  return taken;
}

void Object::unsignal() {
  if (kind_ != Kind::kBroadcast && kind_ != Kind::kLevel) {
    throw InvalidOperationException();
  }

  Spinlock::Region lock(lock_);
  signal_ = 0;
}

bool Object::wait(int64_t timeout) {
  ObjectRef objects[1];
  objects[0] = makeShared();
  return waitMultiple(1, objects, timeout) == 0;
}

int Object::waitMultiple(int number, ObjectRef objects[], int64_t timeout) {
  for (int i = 0; i < number; ++i) {
    if (objects[i]->kind_ == Kind::kNone) {
      throw InvalidOperationException();
    }
  }

  auto thread = currentThread();
  assert(thread->state_ == Thread::State::kRunning);

  // Every block this wait can need, built before any object is touched. Allocation is the only
  // thing in here that can fail, and a failure once a counting object's count has been taken would
  // lose that count for good -- so all of it happens while there is still nothing to unwind, and
  // registering a block below is a splice that cannot throw.
  std::list<WaitBlockRef> blocks;
  for (int i = 0; i < number; ++i) {
    blocks.push_back(std::make_shared<WaitBlock>(objects[i], thread, i));
  }

  // A deadline is one more thing to be woken by rather than a case of its own, so it needs a block
  // like any other object. Held apart from the rest until the timer is armed, because a wait
  // satisfied before then is one the timer never joins.
  std::list<WaitBlockRef> deadline;
  if (timeout > 0) {
    deadline.push_back(std::make_shared<WaitBlock>(thread->timer_, thread, -1));
  }

  // Place the thread into the first wait state: WaitProcessing. In this state, the wait can be
  // aborted by finding a signalled object. It can also be aborted if an object for which a wait
  // block has already been constructed is signalled. A thread in WaitProcessing may be preempted
  // and placed on the ready queue, but its state will not change to Ready.
  thread->state_ = Thread::State::kWaitProcessing;

  int earlyAbort = -1;
  for (int i = 0; i < number; ++i) {
    // If the wait has been aborted (due to an object that the thread is attempting to wait on
    // being signalled), do not process further objects. There is no particular synchronization
    // requirement here -- aborting early is an optimization.
    if (thread->state_ == Thread::State::kWaitAborted) {
      break;
    }

    // All operations on object signal and waiter lists requires the object lock to be held.
    // The thread does not require a lock, as the thread itself (while running) is the only
    // actor to modify its awaiting list.
    Spinlock::Region lock(objects[i]->lock_);

    bool signalled;
    if (objects[i]->kind_ == Kind::kBroadcast || objects[i]->kind_ == Kind::kLevel) {
      // Read rather than taken, so a waiter on one of these leaves it as it found it for whoever
      // else is waiting on the same state.
      signalled = objects[i]->signal_ != 0;
    } else {
      // Taken as the wait is registered rather than when it is satisfied, so that the count belongs
      // to this thread from the moment it is queued for one. Below zero is how many waiters are
      // queued for a count that has not arrived yet.
      --objects[i]->signal_;
      signalled = objects[i]->signal_ >= 0;
    }

    if (signalled) {
      // The object is signalled (with decremented signal count if needed), so the wait is
      // satisfied. This object's block and every block behind it go unregistered, and are let go
      // of when this call returns.
      earlyAbort = i;
      thread->state_ = Thread::State::kWaitAborted;
      break;
    }

    // The block built for this object, which is at the head: every object ahead of it took one, and
    // an object found signalled stops the loop rather than taking one.
    auto &block = *blocks.front();
    assert(block.number == i);

    // Registered with the object and kept by the thread. Both move a block that already exists, so
    // neither can fail now that the count above has been taken.
    objects[i]->waiters_.push_back(block);
    thread->awaiting_.splice(thread->awaiting_.end(), blocks, blocks.begin());
  }

  // If a timeout of 0 is specified and the wait has not been aborted, no signalled objects were
  // found. Clear all wait blocks and return -1, representing a timeout.
  if ((timeout == 0) && (thread->state_ != Thread::State::kWaitAborted)) {
    thread->processWaitBlocks(true);
    return -1;
  }

  // If a non-infinite, non-zero timeout is specified and no signalled object has been found, arm
  // the thread's timer, registering for it first. The order is important to ensure that the wait
  // will be satisfied even if the timer expires immediately.
  if ((timeout > 0) && (thread->state_ != Thread::State::kWaitAborted)) {
    auto timer = thread->timer_;

    {
      Spinlock::Region lock(timer->lock_);
      timer->waiters_.push_back(*deadline.front());
      thread->awaiting_.splice(thread->awaiting_.end(), deadline);
    }

    timer->set(Timer::Type::kRelative, timeout);
  }

  // Commit and request a switch at dispatch level. A signal may still abort this wait until
  // completeSwitch publishes Waiting; until then this processor owns the thread's stack.
  {
    InterruptProtection::Region ipr(Irql::kDispatch);

    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (!thread->state_.compare_exchange_strong(expected, Thread::State::kWaitCommitted)) {
      ipr.lower();

      // If the thread was not in WaitProcessing, the wait must have been aborted.
      assert(expected == Thread::State::kWaitAborted);

      // An early abort consumed an already-signalled object without a wait block, so
      // abandon every block. Otherwise retain the block satisfied by the signaller;
      // abandoning it would return a count the thread has already acquired.
      int ret = thread->processWaitBlocks(earlyAbort != -1);
      if (earlyAbort != -1) {
        ret = earlyAbort;
      }

      return ret;
    }

    // The test hook can delay the scheduler request or deliver a signal in this window.
#ifdef DBG
    auto hook = thread->waitCommitTestHook_;
    thread->waitCommitTestHook_ = nullptr;
    if (!hook || hook(thread->waitCommitTestContext_))
#endif
      invokeScheduler(-1);
  }

  // An IPI request is asynchronous. Keep the wait blocks intact until this thread has resumed
  // after a switch or a signal has aborted the committed wait. Interrupts must remain enabled.
  if (thread->state_.load(std::memory_order_acquire) == Thread::State::kWaitCommitted) {
    do {
      cpuRelax();
    } while (thread->state_.load(std::memory_order_acquire) == Thread::State::kWaitCommitted);
  }

  return thread->processWaitBlocks(false);
}

// Object lock must already be held when calling this function!
void Object::wake(int count, Notifications &pending) {
  assert(count >= 0);

  while (count && !waiters_.empty()) {
    --count;

    // Oldest first, which is what makes waiting on an object first come first served. The block
    // belongs to the thread that is waiting, and that thread cannot reach the point where it lets
    // go without taking this lock -- so it is here for as long as this critical section is.
    auto &block = waiters_.front();
    auto thread = block.thread;

    // Remove wait block from waiters list and mark it as signalled.
    waiters_.pop_front();
    block.signalled = true;

  retry:
    std::underlying_type<Thread::State>::type expected = Thread::State::kWaitProcessing;
    if (thread->state_.compare_exchange_strong(expected, Thread::State::kWaitAborted) ||
        (expected == Thread::State::kWaitAborted) || (expected == Thread::State::kReady)) {
      // If the thread is still processing the wait, abort its wait so that it can complete
      // early. If the thread is already aborted or ready (meaning someone else got to it
      // first), continue processing the waiters list.
      continue;
    } else if (expected == Thread::State::kWaitCommitted) {
      // A DPC cannot wait for the scheduler: both run at dispatch level. Abort while the
      // outgoing processor still owns the stack; completeSwitch will queue it if needed.
      if (thread->state_.compare_exchange_strong(expected, Thread::State::kWaitAborted)) {
        continue;
      }
      goto retry;
    }

    expected = Thread::State::kWaiting;
    if (thread->state_.compare_exchange_strong(expected, Thread::State::kReady)) {
      // Attempt to transition the thread from the Waiting state to Ready. If this is
      // successful, place the thread on the ready queue.
      thread->addToRunQueue();
      continue;
    }

    // The thread is not waiting any more, so somebody else is what resumes it and this must not
    // queue it a second time. Every state it can be in by now is one it is running or runnable in,
    // and the block taken off the list above is answered either way: a thread that was given a
    // count and does not come back for it hands the count back through processWaitBlocks.
    switch (expected) {
    // Another waker moved it, and the scheduler may have run it since.
    case Thread::State::kReady:
    case Thread::State::kRunning:

    // It ran far enough to return from that wait and begin another one.
    case Thread::State::kWaitProcessing:
    case Thread::State::kWaitAborted:
    case Thread::State::kWaitCommitted:

    // It is being torn down. requestTerminate takes a waiter out of its wait exactly as this does,
    // and the thread then runs to a trap return and dies rather than coming back for a signal.
    case Thread::State::kTerminating:
    case Thread::State::kTerminated:
      break;

    // Nothing else can hold a wait block: a thread reaches a waiter list from its own wait and from
    // nowhere else, and never passes through the remaining states while it is on one. Fatal rather
    // than asserted, because the quiet form of this is a waiter that is never queued and a thread
    // that never wakes -- which a build with assertions compiled out would carry for as long as it
    // ran.
    default:
      panic("A waiter was signalled in a state it cannot wait in");
    }
  }

  // Whatever the waiters above took is theirs, so what the watchers see is what is left. A counting
  // object handed everything that arrived to a thread that was blocked on it has nothing here to
  // report, which is what keeps a watcher from telling a port about a message another thread has
  // already been given.
  if (observers_.empty() || !isSignalledLocked()) {
    return;
  }

  for (auto itr = observers_.begin(); itr != observers_.end();) {
    auto &observer = *itr;

    // A broadcast object does not come back: becoming signalled is the whole event, so one packet
    // says it and the registration is finished. A counting one is a level, and its registration
    // outlives the packet -- what a packet from one of those means is that the count was not zero,
    // and it is the consumer draining until there is nothing left that says how much there was.
    if (kind_ == Kind::kBroadcast) {
      itr = observers_.erase(itr);

      // The list's reference goes to the delivery, or is dropped if a packet of this one is already
      // on its way and there is nothing more to say.
      if (observer.claim()) {
        observer.count = signalCountLocked();
        pending.add(observer);
      } else {
        observer.close();
      }

      continue;
    }

    ++itr;
    if (observer.claim()) {
      observer.count = signalCountLocked();
      observer.reference();
      pending.add(observer);
    }
  }
}

void Object::observe(Observer &observer) {
  // Asked here rather than by the caller, which was handed a handle and told nothing about what it
  // names. Something that cannot be waited on has no readiness to report and never will.
  if (kind_ == Kind::kNone) {
    throw InvalidOperationException();
  }

  Notifications pending;

  {
    Spinlock::Region lock(lock_);
    observer.reference();
    observers_.push_back(observer);

    // Already ready, so there is something to say now rather than at the next signal. A binding
    // made against something that is not going to be signalled again -- a process that has already
    // ended, a channel holding messages nobody read -- would otherwise never report at all.
    if (isSignalledLocked() && observer.claim()) {
      observer.count = signalCountLocked();
      observer.reference();
      pending.add(observer);
    }
  }

  pending.flush();
}

Object::Notifications::~Notifications() { assert(queued_.empty()); }

void Object::Notifications::add(Observer &observer) { queued_.push_back(observer); }

void Object::Notifications::flush() {
  while (!queued_.empty()) {
    auto &observer = queued_.front();
    queued_.pop_front();

    // The reference whoever queued it handed over, taken without adding one of its own.
    ObserverRef held(&observer, false);

    // Delivering signals the port, which can fire that port's own watchers -- and those come back
    // to this same queue rather than to a nested flush, so a chain of bindings costs one frame
    // however long user space made it.
    observer.port->post(observer, *this);
  }
}

WaitBlock::WaitBlock(ObjectRef object, class Thread *thread, int number)
    : object(std::move(object)), thread(thread), number(number), signalled(false) {}
} // namespace desktop::kernel
