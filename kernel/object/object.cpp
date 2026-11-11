/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/port.h>
#include <list>

namespace desktop::kernel {
namespace {

// Where every object ID comes from. Processes and threads draw at creation and other objects when
// first asked, so the numbers are in creation order only among processes and threads, which
// Process::list relies on. 64 bits, so it does not wrap.
std::atomic<uint64_t> NextId(0);
} // namespace

Object::Object(Wait wait, uint32_t supported, uint32_t initial, int count, uint64_t id)
    : wait_(wait), supported_(supported), refCount_(0), id_(id), signals_(initial), count_(count) {
  if ((count < 0) || (initial & ~supported)) {
    throw InvalidParameterException();
  }

  if (wait == Wait::kCounting) {
    syncReadyLocked();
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
    // The object is half destroyed and the caller is a pointer going out of scope, so there is no
    // one to report to. Log the message before panicking, since the terminate handler would not say
    // where it was thrown from.
    DbgPrintf("An object's destructor threw: %s", e.what());
    panic("An object could not be destroyed");
  } catch (...) {
    panic("An object could not be destroyed");
  }
}

uint64_t Object::allocateId() { return NextId.fetch_add(1, std::memory_order_relaxed); }

uint64_t Object::assignId() {
  auto expected = kNoId;
  auto drawn = allocateId();
  if (id_.compare_exchange_strong(expected, drawn, std::memory_order_relaxed)) {
    return drawn;
  }

  return expected;
}

void intrusive_ptr_add_ref(Object *object) { object->reference(); }

void intrusive_ptr_release(Object *object) { object->close(); }

void Object::reference() { ++refCount_; }

bool Object::tryReference() {
  auto count = refCount_.load(std::memory_order_relaxed);
  do {
    if (count <= 0) {
      return false;
    }
  } while (!refCount_.compare_exchange_weak(count, count + 1, std::memory_order_relaxed));

  return true;
}

void Object::signal(int count, int maxCount) {
  Notifications pending;
  signal(count, maxCount, pending);

  // Delivered outside the lock the signal was taken under, which is why they were collected.
  pending.flush();
}

void Object::signal(int count, int maxCount, Notifications &pending) {
  // An object no thread waits on changes through changeSignals, which says which signals.
  if (wait_ == Wait::kNone) {
    throw InvalidOperationException();
  }

  Spinlock::Region lock(lock_);
  signalLocked(count, maxCount, pending);
}

// Object lock must already be held when calling this function!
void Object::signalLocked(int count, int maxCount, Notifications &pending) {
  auto before = signals_;

  // A signalled object wakes every waiter, and a wait made afterwards succeeds without blocking.
  if (wait_ == Wait::kSignalled) {
    if (count != 1) {
      throw InvalidParameterException();
    }

    signals_ |= kSignalReady;
    wake(INT_MAX);
    notifyLocked(before, pending);
    return;
  }

  // A counting object wakes up to `count` waiters and adds `count` to the count. The sum is
  // computed in 64 bits so that a count that would overflow is rejected by the comparison instead
  // of wrapping.
  int64_t updated = count_ + count;
  if ((count < 1) || (updated > maxCount)) {
    throw InvalidParameterException();
  }

  // A negative count is the number of blocked waiters, since only a wait that took it below zero
  // blocked. Wake those first; any remaining count raises the signal instead.
  int woken = static_cast<int>(std::min<int64_t>(count, std::max<int64_t>(-count_, 0)));

  count_ = updated;
  wake(woken);

  // Waiters above have taken what they were given, so watchers only see what is left. If a counting
  // object gave everything to blocked threads, kSignalReady stays clear and nothing is reported, so
  // no watcher tells a port about a message another thread already received.
  syncReadyLocked();
  notifyLocked(before, pending);
}

// Object lock must already be held when calling this function!
void Object::syncReadyLocked() {
  if (count_ > 0) {
    signals_ |= kSignalReady;
  } else {
    signals_ &= ~kSignalReady;
  }
}

// Object lock must already be held when calling this function!
uint64_t Object::reportedCountLocked() const {
  if (wait_ == Wait::kSignalled) {
    return 0;
  }

  return static_cast<uint64_t>(std::max<int64_t>(count_, 0));
}

// Object lock must already be held when calling this function!
uint32_t Object::triggerForLocked(const Observer &observer, uint32_t before) const {
  if (observer.options & kWaitEdge) {
    return signals_ & ~before & observer.mask;
  }

  return signals_ & observer.mask;
}

// Object lock must already be held when calling this function!
void Object::recordLocked(Observer &observer, uint32_t trigger) const {
  observer.trigger = trigger;
  observer.observed = signals_;
  observer.count = reportedCountLocked();
}

// Object lock must already be held when calling this function!
void Object::notifyLocked(uint32_t before, Notifications &pending) {
  for (auto itr = observers_.begin(); itr != observers_.end();) {
    auto &observer = *itr;
    auto trigger = triggerForLocked(observer, before);
    if (!trigger) {
      ++itr;
      continue;
    }

    // A one-shot binding is finished with its first packet, so it leaves the list now. A persistent
    // one stays: a level binding is offered again as its packet is delivered (see Observer::rearm),
    // and an edge binding at the next rise.
    if (observer.options & kWaitOnce) {
      itr = observers_.erase(itr);

      // The list's reference passes to the delivery, or is dropped if a packet is already on its
      // way.
      if (observer.claim()) {
        recordLocked(observer, trigger);
        pending.add(observer);
      } else {
        observer.close();
      }

      continue;
    }

    ++itr;
    if (observer.claim()) {
      recordLocked(observer, trigger);
      observer.reference();
      pending.add(observer);
    }
  }
}

int Object::claimSignals(int max) {
  assert(max >= 0);

  Spinlock::Region lock(lock_);
  int taken = static_cast<int>(std::min<int64_t>(max, std::max<int64_t>(count_, 0)));
  count_ -= taken;
  syncReadyLocked();
  return taken;
}

uint32_t Object::changeSignals(uint32_t clear, uint32_t set) {
  Notifications pending;
  auto signals = changeSignals(clear, set, pending);
  pending.flush();
  return signals;
}

uint32_t Object::changeSignals(uint32_t clear, uint32_t set, Notifications &pending) {
  Spinlock::Region lock(lock_);
  return changeSignalsLocked(clear, set, pending);
}

uint32_t Object::changeSignals(uint32_t clear, uint32_t set, uint64_t count,
                               Notifications &pending) {
  // A waited-on count belongs to signal() and claimSignals().
  if (wait_ != Wait::kNone) {
    throw InvalidOperationException();
  }

  Spinlock::Region lock(lock_);
  count_ = static_cast<int64_t>(count);
  return changeSignalsLocked(clear, set, pending);
}

// Object lock must already be held when calling this function!
uint32_t Object::changeSignalsLocked(uint32_t clear, uint32_t set, Notifications &pending) {
  // A signal the object does not have, or the kSignalReady that a count or flag decides, would
  // leave watchers and waiters disagreeing.
  if (((clear | set) & ~supported_) || ((wait_ != Wait::kNone) && ((clear | set) & kSignalReady))) {
    throw InvalidOperationException();
  }

  auto before = signals_;
  signals_ = (signals_ & ~clear) | set;

  // Every watcher now owed a packet that has none on its way. One already queued reports the
  // signals as they were when it was claimed; the consumer reads the current ones when it acts.
  notifyLocked(before, pending);
  return signals_;
}

uint32_t Object::signals() {
  Spinlock::Region lock(lock_);
  return signals_;
}

void Object::unsignal() {
  Spinlock::Region lock(lock_);
  unsignalLocked();
}

// Object lock must already be held when calling this function!
void Object::unsignalLocked() {
  if (wait_ != Wait::kSignalled) {
    throw InvalidOperationException();
  }

  signals_ &= ~kSignalReady;
}

bool Object::wait(int64_t timeout) {
  ObjectRef objects[1];
  objects[0] = makeShared();
  return waitMultiple(1, objects, timeout) == 0;
}

int Object::waitMultiple(int number, ObjectRef objects[], int64_t timeout) {
  // An object no thread waits on is watched only through ports, so it never has waiters to wake.
  for (int i = 0; i < number; ++i) {
    if (objects[i]->wait_ == Wait::kNone) {
      throw InvalidOperationException();
    }
  }

  auto thread = currentThread();
  assert(thread->state_ == Thread::State::kRunning);

  // Build every wait block before touching any object. Allocation is the only thing here that can
  // fail, and failing after a counting object's count was taken would lose that count, so it all
  // happens first; registering a block below is a splice that cannot throw.
  std::list<WaitBlockRef> blocks;
  for (int i = 0; i < number; ++i) {
    blocks.push_back(std::make_shared<WaitBlock>(objects[i], thread, i));
  }

  // A deadline is just another wakeup source, so it gets a block like any object. Kept separate
  // until the timer is armed, since a wait satisfied before then never uses it.
  std::list<WaitBlockRef> deadline;
  if (timeout > 0) {
    deadline.push_back(std::make_shared<WaitBlock>(thread->timer_, thread, -1));
  }

  // Place the thread into the first wait state: WaitProcessing. In this state, the wait can be
  // aborted by finding a signalled object. It can also be aborted if an object for which a wait
  // block has already been constructed is signalled. A thread in WaitProcessing may be preempted
  // and placed on the ready queue, but its state will not change to Ready.
  thread->state_ = Thread::State::kWaitProcessing;

  // A thread asked to terminate while it was on its way here, running or preempted in a system
  // call, was at most interrupted (see Thread::requestTerminate), and nothing would ever wake it
  // from this wait: it dies at its next return to ring three, which the wait would postpone
  // forever. So it waits for nothing, and the wait returns unsatisfied as one abandoned by
  // requestTerminate does.
  //
  // Read after publishing WaitProcessing, and requestTerminate sets the flag before reading the
  // state, both sequentially consistent: either this sees the flag or requestTerminate sees
  // WaitProcessing and aborts the wait itself.
  if (thread->terminate_.load()) {
    thread->state_ = Thread::State::kWaitAborted;
  }

  // A thread suspended while it runs in the kernel counts as stopped once it blocks, since it
  // cannot reach ring three without stopping. Ordered against Thread::updateStop as the
  // termination check above is against requestTerminate. See kernel/exceptions.md.
  if (thread->stop_.load()) {
    thread->noteStoppedInKernel();
  }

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
    if (objects[i]->wait_ == Wait::kSignalled) {
      // Read, not taken, so this wait leaves the state as it found it for other waiters.
      signalled = objects[i]->signals_ & kSignalReady;
    } else {
      // Take the count when registering rather than when satisfied, so it belongs to this thread
      // from the moment it is queued. A negative count is the number of waiters queued for counts
      // that have not arrived.
      --objects[i]->count_;
      signalled = objects[i]->count_ >= 0;
      objects[i]->syncReadyLocked();
    }

    if (signalled) {
      // The object is signalled (and its count taken if needed), so the wait is satisfied. This
      // object's block and all later ones are never registered, and are freed when this call
      // returns.
      earlyAbort = i;
      thread->state_ = Thread::State::kWaitAborted;
      break;
    }

    // This object's block is at the head: each earlier object took one, and a signalled object
    // stops the loop without taking one.
    auto &block = *blocks.front();
    assert(block.number == i);

    // Both operations move an existing block, so neither can fail now that the count has been
    // taken.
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
  // will be satisfied even if the timer expires immediately. A wait names no slack, so it takes the
  // thread's default: every deadline a program waits for comes through here.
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

  // The scheduler has run on this processor, so what a Handoff left queued has been dealt with.
  thread->handingOff_.store(false, std::memory_order_relaxed);

  return thread->processWaitBlocks(false);
}

// Object lock must already be held when calling this function!
void Object::wake(int count) {
  assert(count >= 0);

  while (count && !waiters_.empty()) {
    --count;

    // Oldest first, so waiting is first come, first served. The block belongs to the waiting
    // thread, which cannot release it without taking this lock, so it stays valid for this critical
    // section.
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
      thread->noteWake(type());
      thread->addToRunQueue();
      continue;
    }

    // The thread is no longer waiting, so someone else resumes it and it must not be queued twice.
    // In every state it can be in now it is running or runnable, and the block removed above is
    // accounted for either way: a thread given a count that does not come back for it returns the
    // count through processWaitBlocks.
    switch (expected) {
    // Another waker moved it, and the scheduler may already have run it.
    case Thread::State::kReady:
    case Thread::State::kRunning:

    // It ran far enough to return from that wait and start another.
    case Thread::State::kWaitProcessing:
    case Thread::State::kWaitAborted:
    case Thread::State::kWaitCommitted:

    // It is being terminated. requestTerminate takes a waiter out of its wait just as this does,
    // and the thread runs to a trap return and dies.
    case Thread::State::kTerminating:
    case Thread::State::kTerminated:
      break;

    // No other state can hold a wait block: a thread only reaches a waiter list from its own wait
    // and never passes through other states while on one. Panic rather than assert, because
    // otherwise this shows up as a thread that never wakes, and assertions may be compiled out.
    default:
      panic("A waiter was signalled in a state it cannot wait in");
    }
  }
}

void Object::observe(Observer &observer) {
  // Checked here rather than only by the caller, which only has a handle. An object with none of
  // the watched signals has nothing to report.
  if (!(observer.mask & supported_)) {
    throw InvalidOperationException();
  }

  Notifications pending;

  {
    Spinlock::Region lock(lock_);

    // Released before it was registered, as when the handle it was made through closes while
    // objectWaitAsync is still binding. Releasing sets this under this lock, so a binding listed
    // here is always one its release will find; one listed after would stay forever.
    if (observer.canceled.load(std::memory_order_relaxed)) {
      return;
    }

    // A level binding already ready reports now rather than at the next change. Otherwise a binding
    // to something that will not change again (a process that already exited, a channel with
    // unread messages) would never report. An edge binding reports only rises after it was made.
    uint32_t trigger = (observer.options & kWaitEdge) ? 0 : (signals_ & observer.mask);

    // A one-shot binding already ready is finished by this packet, so it is never listed.
    if (trigger && (observer.options & kWaitOnce)) {
      if (observer.claim()) {
        recordLocked(observer, trigger);
        observer.reference();
        pending.add(observer);
      }
    } else {
      observer.reference();
      observers_.push_back(observer);

      if (trigger && observer.claim()) {
        recordLocked(observer, trigger);
        observer.reference();
        pending.add(observer);
      }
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

    // Adopt the reference the queuer handed over.
    ObserverRef held(&observer, false);

    // Delivering signals the port, which can fire that port's watchers. Those are appended to this
    // same queue rather than flushed recursively, so a chain of bindings uses one stack frame
    // however long it is.
    observer.port->post(observer, *this);
  }
}

WaitBlock::WaitBlock(ObjectRef object, class Thread *thread, int number)
    : object(std::move(object)), thread(thread), number(number), signalled(false) {}
} // namespace desktop::kernel
