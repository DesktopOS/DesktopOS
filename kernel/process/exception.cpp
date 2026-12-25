/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exceptions and suspension
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <cstring>
#include <kernel/channel.h>
#include <kernel/exception.h>
#include <kernel/processor.h>

// How a thread stops: for an exception, offered to its process's stages in turn, or for a
// suspension, at its next return to ring three. See kernel/exceptions.md.
namespace desktop::kernel {

Exception::Exception(ThreadRef thread)
    : Object(Wait::kSignalled, kSignalReady), thread_(std::move(thread)) {}

bool Exception::resolve(ExceptionResolution resolution) {
  {
    Spinlock::Region lock(lock_);
    if (decided_) {
      return false;
    }

    decided_ = true;
    resolution_ = resolution;
  }

  // The faulting thread reads the resolution once its wait on this returns, which this causes.
  signal();
  return true;
}

void Exception::abandon() {
  Spinlock::Region lock(lock_);
  decided_ = true;
}

void Exception::handleOpened(HandleRights) { ++handles_; }

void Exception::handleClosed(HandleRights) {
  // The last handle gone undecided passes the exception to the next stage, whether it was closed
  // from a table, dropped with an unread message or with its channel, or with its process.
  if (--handles_ == 0) {
    resolve(ExceptionResolution::kPass);
  }
}

Suspension::Suspension(ThreadRef thread) : thread_(std::move(thread)) { thread_->suspend(); }

Suspension::Suspension(ProcessRef process) : process_(std::move(process)) { process_->suspend(); }

Suspension::~Suspension() {
  if (thread_) {
    thread_->resume();
  } else {
    process_->resume();
  }
}

bool Thread::stopWanted() const { return suspensions_ || process_->suspended(); }

void Thread::syncSuspendedLocked(Object::Notifications &pending) {
  auto stopped = inException_ || (stop_.load() && (parked_ || stoppedInKernel_));
  changeSignalsLocked(stopped ? 0 : kSignalSuspended, stopped ? kSignalSuspended : 0, pending);
}

void Thread::suspend() {
  {
    Spinlock::Region lock(lock_);
    ++suspensions_;
  }

  updateStop();
}

void Thread::resume() {
  {
    Spinlock::Region lock(lock_);
    assert(suspensions_);
    --suspensions_;
  }

  updateStop();
}

void Thread::updateStop() {
  Object::Notifications pending;
  auto wake = false;
  auto kick = false;

  {
    Spinlock::Region lock(lock_);
    auto want = stopWanted();

    // Sequentially consistent, like terminate_: a thread entering a wait publishes WaitProcessing
    // and then reads this, and the state is read below after storing it, so one of the two sees
    // the other. See noteStoppedInKernel.
    stop_.store(want);

    if (want) {
      // A thread not yet started, or blocked in the kernel, cannot reach ring three without
      // stopping first, so it counts as stopped now. One running is interrupted so it gets to a
      // trap return.
      auto state = state_.load();
      if (!started_ || (state == State::kWaiting) || (state == State::kWaitCommitted) ||
          (state == State::kWaitProcessing) || (state == State::kWaitAborted)) {
        stoppedInKernel_ = true;
      }

      kick = !parked_ && !stoppedInKernel_;
    } else {
      stoppedInKernel_ = false;
      wake = parked_;
    }

    syncSuspendedLocked(pending);
  }

  pending.flush();

  if (wake) {
    resume_->release();
  }

  if (kick) {
    interrupt();
  }
}

void Thread::noteStoppedInKernel() {
  Object::Notifications pending;

  {
    Spinlock::Region lock(lock_);
    if (!stopWanted() || parked_) {
      return;
    }

    stoppedInKernel_ = true;
    syncSuspendedLocked(pending);
  }

  pending.flush();
}

void Thread::interrupt() {
  // The calling thread is in a system call, and stops on its way out of it.
  if (this == currentThread()) {
    return;
  }

  // As requestTerminate does: a thread running elsewhere reaches a trap return at the scheduler
  // interrupt. One that is ready but not running reaches one when it is next switched to.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if (pcb(i)->currentThread == this) {
      invokeScheduler(i);
      return;
    }
  }
}

void Thread::stopAtReturn(TrapFrame *frame) {
  auto *self = currentThread();
  self->userFrame_ = frame;

  for (;;) {
    {
      Object::Notifications pending;
      Spinlock::Region lock(self->lock_);

      // A thread asked to terminate goes on to its trap return, which ends it. Otherwise it waits
      // until nothing wants it stopped. Both are decided under the lock that readers and writers of
      // its state hold, so none of them sees it stopped once it has left.
      auto leaving = !self->stopWanted() || self->terminate_.load();
      self->parked_ = !leaving;
      self->stoppedInKernel_ = false;
      self->syncSuspendedLocked(pending);
      lock.release();
      pending.flush();

      if (leaving) {
        return;
      }
    }

    // Aborted by a request to terminate, like any wait. A release left over from an earlier stop
    // returns at once, and the loop finds it still stopped.
    self->resume_->wait();
  }
}

bool Thread::stateReadableLocked() const {
  return (this == currentThread()) || inException_ || parked_ || !started_ ||
         (stop_.load() && stoppedInKernel_);
}

bool Thread::stateWritableLocked() const {
  return (this == currentThread()) || inException_ || parked_ || !started_;
}

Thread::StateResult Thread::readState(ThreadStateKind kind, void *buffer) {
  Spinlock::Region lock(lock_);
  if (!stateReadableLocked() || !userFrame_) {
    return StateResult::kNotStopped;
  }

  switch (kind) {
  case ThreadStateKind::kGeneral:
    readGeneralState(*userFrame_, reinterpret_cast<uintptr_t>(threadPointer_),
                     *static_cast<ThreadGeneralState *>(buffer));
    break;
  case ThreadStateKind::kVector:
    readVectorState(*userFrame_, *static_cast<ThreadVectorState *>(buffer));
    break;
  case ThreadStateKind::kSingleStep:
    *static_cast<uint32_t *>(buffer) = readSingleStep(*userFrame_, *this);
    break;
  }

  return StateResult::kDone;
}

Thread::StateResult Thread::writeState(ThreadStateKind kind, const void *buffer) {
  Spinlock::Region lock(lock_);
  if (!stateWritableLocked() || !userFrame_) {
    return StateResult::kNotStopped;
  }

  switch (kind) {
  case ThreadStateKind::kGeneral: {
    const auto &state = *static_cast<const ThreadGeneralState *>(buffer);
    if (!writeGeneralState(*userFrame_, state)) {
      return StateResult::kRefused;
    }

    setThreadPointer(reinterpret_cast<void *>(threadPointerOf(state)));

    // Written by its own call: the call returns no result over what it wrote.
    if (this == currentThread()) {
      keepFrame_ = true;
    }
    break;
  }

  case ThreadStateKind::kVector:
    if (!writeVectorState(*userFrame_, *static_cast<const ThreadVectorState *>(buffer))) {
      return StateResult::kRefused;
    }
    break;

  case ThreadStateKind::kSingleStep:
    writeSingleStep(*userFrame_, *this, *static_cast<const uint32_t *>(buffer));
    break;
  }

  fullReturn_ = true;
  ++frameWrites_;
  return StateResult::kDone;
}

Thread::StateResult Thread::continueWith(const ThreadGeneralState &general,
                                         const ThreadVectorState *vector) {
  assert(this == currentThread());

  // Both or neither: applied to a copy, and the copy kept only if both were accepted.
  auto &frame = *userFrame_;
  auto replacement = frame;
  if (!writeGeneralState(replacement, general) ||
      (vector && !writeVectorState(replacement, *vector))) {
    return StateResult::kRefused;
  }

  frame = replacement;
  setThreadPointer(reinterpret_cast<void *>(threadPointerOf(general)));
  keepReplacedFrame();
  ++frameWrites_;
  return StateResult::kDone;
}

bool Thread::raiseException(ExceptionReport &report) {
  assert(this == currentThread());
  auto &process = *process_;

  // Already being ended, as when its process is exiting: the trap return ends it, and nobody is
  // asked about a process that is going anyway.
  if (terminate_.load()) {
    return true;
  }

  report.processId = process.getId();
  report.threadId = getId();

  {
    Object::Notifications pending;
    Spinlock::Region lock(lock_);
    inException_ = true;
    syncSuspendedLocked(pending);
    lock.release();
    pending.flush();
  }

  // The debugger first, then the process, the debugger again if it asked, then the supervisor.
  struct Step {
    ExceptionStage stage;
    bool second;
  };
  static constexpr Step kOrder[] = {
      {ExceptionStage::kDebugger, false},
      {ExceptionStage::kProcess, false},
      {ExceptionStage::kDebugger, true},
      {ExceptionStage::kSupervisor, false},
  };

  auto resume = false;
  for (const auto &step : kOrder) {
    auto record = process.exceptionStage(step.stage);
    if (!record.channel) {
      continue;
    }

    // The thread serving the process's stage is the one that would decide its own exception.
    if ((step.stage == ExceptionStage::kProcess) && (record.servingThread == getId())) {
      continue;
    }

    if (step.second && !record.secondChance) {
      continue;
    }

    // A supervisor decides whether the process ends, and a crash reporter there wants to see what
    // the fault left, so nothing else of the process runs meanwhile.
    auto suspendOthers = step.stage == ExceptionStage::kSupervisor;
    if (suspendOthers) {
      process.suspend();
    }

    auto exception = (new Exception(makeShared<Thread>()))->makeShared<Exception>();

    ChannelMessage message;
    message.data.reset(new uint8_t[sizeof(report)]);
    memcpy(message.data.get(), &report, sizeof(report));
    message.size = sizeof(report);
    message.handles.resize(1);

    auto rights = ExceptionRights::kTransfer | ExceptionRights::kObserve;
    if (record.resumable) {
      rights = rights | ExceptionRights::kResume;
    }

    // Counted before it can be closed: a message dropped undelivered closes it at once.
    exception->handleOpened(HandleRights(rights));
    message.handles[0].object = exception;
    message.handles[0].rights = HandleRights(rights);

    if (static_cast<Channel &>(*record.channel).post(std::move(message))) {
      exception->wait();
    }

    if (suspendOthers) {
      process.resume();
    }

    // Asked to terminate while waiting: go on to the trap return, which ends the thread.
    if (terminate_.load()) {
      exception->abandon();
      resume = true;
      break;
    }

    auto resolution = exception->resolution();
    if (resolution == ExceptionResolution::kResume) {
      resume = true;
      break;
    }
    if (resolution == ExceptionResolution::kTerminate) {
      break;
    }
  }

  {
    Object::Notifications pending;
    Spinlock::Region lock(lock_);
    inException_ = false;

    // Still in the kernel, so a suspension that remains keeps it stopped until it parks.
    if (stopWanted()) {
      stoppedInKernel_ = true;
    }
    syncSuspendedLocked(pending);
    lock.release();
    pending.flush();
  }

  return resume;
}

ThreadRef Process::findThread(uint64_t id) {
  Spinlock::Region lock(lock_);
  for (auto &thread : threads_) {
    // See threads() for why it may have no reference left.
    if ((thread.getId() == id) && thread.tryReference()) {
      return ThreadRef(&thread, false);
    }
  }

  return nullptr;
}

void Process::suspend() {
  suspensions_.fetch_add(1);

  // A thread created after the snapshot reads the count when it starts; see Thread::start.
  for (const auto &thread : threads()) {
    thread->updateStop();
  }
}

void Process::resume() {
  assert(suspensions_.load());
  suspensions_.fetch_sub(1);

  for (const auto &thread : threads()) {
    thread->updateStop();
  }
}

bool Process::setExceptionStage(ExceptionStage stage, ExceptionStageRecord record) {
  auto index = static_cast<size_t>(stage);
  if (index >= kExceptionStages) {
    throw InvalidParameterException();
  }

  // A stage whose reader has closed its end is free again.
  ObjectRef previous;
  {
    Spinlock::Region lock(lock_);
    previous = exceptionStages_[index].channel;
  }
  if (previous && static_cast<Channel &>(*previous).peerOpen()) {
    return false;
  }

  // Released after the lock, since dropping a channel end runs arbitrary destructors.
  ObjectRef replaced;

  Spinlock::Region lock(lock_);

  // Teardown has released the stages, and nothing will raise an exception again. A changed slot
  // means another caller took the stage since the check above.
  auto &slot = exceptionStages_[index];
  if ((state_ == State::kExited) || (slot.channel != previous)) {
    return false;
  }

  replaced = std::move(slot.channel);
  slot = std::move(record);
  return true;
}

bool Process::setFaultRecovery(uintptr_t start, uintptr_t end, uintptr_t recovery) {
  Spinlock::Region lock(lock_);
  if (recovers_.load(std::memory_order_relaxed)) {
    return false;
  }

  recoveryStart_ = start;
  recoveryEnd_ = end;
  recovery_ = recovery;
  recovers_.store(true, std::memory_order_release);
  return true;
}

Process::ExceptionStageRecord Process::exceptionStage(ExceptionStage stage) {
  ExceptionStageRecord record;

  {
    Spinlock::Region lock(lock_);
    record = exceptionStages_[static_cast<size_t>(stage)];
  }

  // Checked outside the process lock, since it takes the channel's.
  if (record.channel && !static_cast<Channel &>(*record.channel).peerOpen()) {
    record.channel = nullptr;
  }

  return record;
}
} // namespace desktop::kernel
