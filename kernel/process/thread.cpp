/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread object
 *   Desktop Kernel Core Component
 **********************************************************/
// For writeMsr and kIA32FsBase, which the thread pointer is kept in.
#include <private/kernel.h>
#include <private/process.h>

namespace desktop::kernel {

constexpr uint_fast64_t kMinQuantum = 10000;
constexpr uint_fast64_t kMaxQuantum = 50000;
std::deque<Thread *> *RunQueue[kMaxPriority + 1];
static Spinlock SchedulerLock;

static void schedule() {
  uint_fast8_t lowestPriority = UINT_FAST8_MAX;
  uint_fast64_t highestQuantum = 0;
  int selected;

  // Nothing is running on this processor yet, which is only the case while it is being started: the
  // run queue is still being built and the scheduler has never been asked to run. Whoever is
  // building it asks once when it is done, so that queueing a second thread is possible -- a kick
  // from here would hand the processor over on the first one and never come back to queue the rest.
  if (!currentPcb()->currentThread) {
    return;
  }

  Lock::Region lock(SchedulerLock);

  for (auto priority = kMaxPriority; priority >= 0; --priority) {
    if (RunQueue[priority]->empty()) {
      continue;
    }

    // Find the lowest priority thread currently running on any processor and update all quanta.
    for (auto i = 0; i < processorCount(); ++i) {
      lowestPriority = std::min(pcb(i)->currentThread->getAbsolutePriority(), lowestPriority);
      updateQuantum(pcb(i));
    }

    // If all processors are running higher priority threads, there is nothing left to do.
    if (lowestPriority > priority) {
      return;
    }

    // Find the thread with the longest quantum.
    for (auto i = 0; i < processorCount(); ++i) {
      if ((pcb(i)->currentThread->getAbsolutePriority() == lowestPriority) &&
          (pcb(i)->quantum >= highestQuantum)) {
        highestQuantum = pcb(i)->quantum;
        selected = i;
      }
    }
  }

  lock.release();

  // No thread has run long enough to be preempted.
  if (highestQuantum < kMinQuantum) {
    return;
  }

  invokeScheduler(selected);
}

Thread::Thread(unsigned id, Process *process, ThreadFunction address, void *context,
               void *entryPoint, void *stackTop)
    : Object("/System/Processes/" + std::to_string(process->getId()) + "/" + std::to_string(id),
             InternalFlags::kWaitableNotify),
      context_(context), entryPoint_(entryPoint), function_(address), id_(id),
      kernelStackBase_(nullptr), kernelStackPointer_(nullptr), nvContext_(new NvContext()),
      priority_(Priority::kNormal), process_(process), queuedPriority_(0), threadPointer_(nullptr),
      timer_(Timer::create()), userStackTop_(stackTop), state_(State::kCreating),
      terminate_(false) {
  kernelStackBase_ =
      reinterpret_cast<uintptr_t *>(reserveMapping((kMKernelStackPages + 1) * kPageSize));

  commitPages(addPtr(kernelStackBase_, kPageSize), kMKernelStackPages * kPageSize,
              MemoryPermissions::kReadWrite);

  kernelStackPointer_ = addPtr(kernelStackBase_, (kMKernelStackPages + 1) * kPageSize - 8);
  prepareKernelStack();

  queuedPriority_ = getAbsolutePriority();

  if (address == idleThread) {
    // The idle thread is never explicitly started.
    state_ = State::kReady;
  } else {
    state_ = State::kSuspended;
  }

  initializationComplete();
}

Thread::~Thread() {
  // Every wait block is taken down by processWaitBlocks on the way through terminateSelf. One left
  // here would be a shared_ptr in some other object's waiter set holding a raw pointer to this.
  assert(awaiting_.empty());

  if (kernelStackPointer_) {
    decommitPages(addPtr(kernelStackBase_, kPageSize), kMKernelStackPages * kPageSize);
  }

  if (kernelStackBase_) {
    freeReservation(kernelStackBase_, (kMKernelStackPages + 1) * kPageSize);
  }
}

void Thread::addToRunQueue() {
  auto priority = getAbsolutePriority();
  state_ = State::kReady;

  {
    Lock::Region lock(SchedulerLock);
    RunQueue[priority]->push_back(this);
  }

  schedule();
}

ThreadRef Thread::create(ThreadFunction address, void *context) {
  if (!address) {
    throw InvalidParameterException();
  }

  auto thread =
      (new Thread(NextId++, currentPcb()->currentProcess, address, context, nullptr, nullptr))
          ->makeShared<Thread>();

  // Registered with the process here rather than in the constructor, which is what makes the thread
  // findable by a process exit. A process that is already ending refuses it, and the throw then
  // destroys a finished object and gives back its kernel stack -- where a constructor throwing past
  // the allocation would leave it behind.
  thread->process_->addThread(thread.get());
  return thread;
}

ThreadRef Thread::create(ProcessRef process, void *entryPoint, void *stackTop, void *argument) {
  if (!process || process->isSystem() || !entryPoint || !stackTop) {
    throw InvalidParameterException();
  }

  // Both are loaded by the iretq that puts the thread in ring three. An address outside the lower
  // half is not canonical, and iretq faults on one before the privilege change -- which would be a
  // fault with a kernel code segment, indistinguishable from a kernel bug, rather than the thread's
  // own problem.
  if (!isUserRange(entryPoint, 1) || !isUserRange(stackTop, 1)) {
    throw InvalidParameterException();
  }

  auto thread = (new Thread(NextId++, process.get(), nullptr, argument, entryPoint, stackTop))
                    ->makeShared<Thread>();

  thread->process_->addThread(thread.get());
  return thread;
}

ThreadRef Thread::current() { return currentPcb()->currentThread->makeShared<Thread>(); }

uint_fast8_t Thread::getAbsolutePriority() {
  auto priority =
      static_cast<int_fast8_t>(process_->getPriority()) + static_cast<int_fast8_t>(priority_);

  priority = std::max(priority, 0);
  priority = std::min(priority, 8);
  return priority;
}

handle Thread::getId() { return id_; }

// The fixed top of the kernel stack, which is where a trap from user mode has to land. This is not
// kernelStackPointer_: that tracks where the thread is currently suspended and moves as it runs.
void *Thread::kernelStackTop() const {
  return addPtr(kernelStackBase_, (kMKernelStackPages + 1) * kPageSize);
}

Thread::Priority Thread::getPriority() { return priority_; }

ProcessRef Thread::getProcess() { return process_; }

Thread::State Thread::getState() { return static_cast<State>(state_.load()); }

void Thread::prepareKernelStack() {
  // The top of the stack after returning from the trap is 16 bytes from the top of the stack.
  uintptr_t top = reinterpret_cast<uintptr_t>(kernelStackPointer_ - 1);

  // Erase top of stack where execution will begin.
  *kernelStackPointer_-- = 0;
  *kernelStackPointer_-- = 0;

  // Align stack pointer down to 16 byte alignment.
  --kernelStackPointer_;

  // Allocate trap frame on stack.
  TrapFrame *frame;
  kernelStackPointer_ -= sizeof(*frame) / sizeof(uintptr_t);

  // Clear trap frame.
  frame = reinterpret_cast<TrapFrame *>(kernelStackPointer_);
  memset(frame, 0, sizeof(*frame));

  // A cleared floating point image is not a valid starting state. The trap return reloads the x87
  // control word and mxcsr from it wholesale, and zero in either means round to zero with every
  // exception unmasked -- so the thread's first inexact result would fault rather than round.
  frame->fpu.controlWord = kInitialControlWord;
  frame->fpu.mxcsr = kInitialMxcsr;

  // CPUID, IF, and reserved 1 in bit 1. IOPL stays at zero, so a user thread cannot touch the I/O
  // ports or the interrupt flag.
  frame->rflags = 0x200202;

  // What decides the shape of the frame is whether there is a kernel function to enter, not which
  // process the thread belongs to. The trampoline reads function_ and context_, so a thread without
  // one has nothing for it to do.
  if (function_) {
    // Thread execution begins with rsp 16 bytes from the top of the stack.
    frame->rsp = top;
    frame->cs = kKernelCodeSelector;
    frame->ss = kKernelDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(kernelThreadStart);
  } else {
    // A user thread needs no entry trampoline: the iretq that ends every trap return already pops
    // cs and ss, so giving it ring three selectors is the whole of the privilege change. It also
    // restores rdi from the frame, which is what carries the argument to the entry point.
    frame->rsp = reinterpret_cast<uintptr_t>(userStackTop_);
    frame->rdi = reinterpret_cast<uintptr_t>(context_);
    frame->cs = kUserCodeSelector;
    frame->ss = kUserDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(entryPoint_);
  }
}

void Thread::setThreadPointer(void *address) {
  threadPointer_ = address;

  // Take effect now as well as on the next switch: the thread that is setting this is the one
  // running, and it returns to ring three from the system call without going through the scheduler.
  if (this == currentPcb()->currentThread) {
    writeMsr(kIA32FsBase, reinterpret_cast<uint64_t>(address));
  }
}

int Thread::processWaitBlocks(bool aborted) {
  int ret = -1;
  for (auto itr = awaiting_.begin(); itr != awaiting_.end(); ++itr) {
    auto block = *itr;
    auto object = block->object;

    {
      Lock::Region lock(object->lock_);

      // Erase the wait block from the object waiters list (if it hasn't been already).
      object->waiters_.erase(block);

      // If this is an aborted wait (meaning we will not be acquiring the object), increment
      // the signal. If the object signalled this wait block (and this can be examined
      // atomically since the object lock is held), call Signal so that an additional waiter
      // can be released. If not signalled, this thread had no ownership, so simply increment
      // the signal count.
      if (aborted && (object->flags_ & InternalFlags::kWaitableSync)) {
        if (block->signalled) {
          object->signal();
        } else {
          ++object->signal_;
        }
      }
    }

    // If this is the lowest index signalled object, it is the one for which the wait will be
    // satisfied. Set aborted to true to signify that all other object waits must be abandoned.
    if (block->signalled && (ret == -1)) {
      ret = block->number;
      aborted = true;
    }
  }

  awaiting_.clear();

  // The state may have been WaitAborted.
  state_ = State::kRunning;
  return ret;
}

void Thread::selectThread() {
  Thread *current = currentPcb()->currentThread;
  Thread *selected = nullptr;
  bool timerNeeded = false;

  Lock::Region lock(SchedulerLock);
  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = RunQueue[i]->front();
    RunQueue[i]->pop_front();

    // If there are other threads at the current priority waiting to run, set a timer to
    // ensure that the thread is preempted.
    if (RunQueue[i]->size()) {
      timerNeeded = true;
    }

    break;
  }

  int oldPriority;
  if (current) {
    oldPriority = current->getAbsolutePriority();
  }

  if (!selected && current && (current->state_ == State::kRunning)) {
    return;
  } else if (selected) {
    assert((selected->state_ == State::kReady) || (current->state_ == State::kWaitAborted) ||
           (current->state_ == State::kWaitProcessing));
  } else {
    selected = currentPcb()->idleThread.get();
  }

  // Reset quantum information since a new thread has been selected. The order is very important
  // since this information can be updated externally (e.g. by the timer handler).
  auto now = getMonotonicTicks();
  currentPcb()->lastQuantumTick = now;
  currentPcb()->quantum = 0;

  // Do not transition special states (such as wait) to running.
  if (selected->state_ == State::kReady) {
    selected->state_ = State::kRunning;
  }

  currentPcb()->currentThread = selected;

  // Point the task state segment at the incoming thread's kernel stack, so that a later trap out of
  // user mode lands on the right one.
  setKernelStack(selected->kernelStackTop());

  // Restore the incoming thread's fs base. It is a processor register rather than part of the trap
  // frame, so nothing else puts it back, and a user thread that returned to ring three with another
  // thread's fs would read that thread's errno and stack guard. Kernel threads never dereference
  // fs, so zero is the right thing for them rather than a value to be skipped.
  writeMsr(kIA32FsBase, reinterpret_cast<uint64_t>(selected->threadPointer_));

  // Load the incoming thread's address space. The upper half is shared and global, so the switch
  // only costs the outgoing process's user translations -- and nothing at all when the two threads
  // belong to the same process, which is the common case.
  auto process = selected->process_.get();
  if (process != currentPcb()->currentProcess) {
    currentPcb()->currentProcess = process;
    currentPcb()->pageDirectory = process->getPageDirectory();
    switchAddressSpace(currentPcb()->pageDirectory);
  }

  // The outgoing thread goes back on a queue, so this runs under the same lock the queues were read
  // under. Releasing first would let two processors deschedule at once and push into a deque
  // another one is taking the front off, which produces a thread pointer that was never a thread.
  if (current) {
    if (current->state_ == State::kRunning) {
      // Set the previous thread to the Ready state and add it to the queue so that it can run
      // again.
      current->state_ = State::kReady;
      RunQueue[oldPriority]->push_back(current);
    } else if ((current->state_ == State::kWaitAborted) ||
               (current->state_ == State::kWaitProcessing)) {
      // Threads that are processing or aborting a wait may be preempted and rescheduled, but
      // their state must not change.
      RunQueue[oldPriority]->push_back(current);
    } else {
      // A WaitCommitted thread transitions to Waiting once it is fully descheduled. This must
      // happen in the interrupt handler once the stack has been switched, and a Terminating thread
      // transitions to Terminated at the same point and for the same reason -- it is the moment the
      // processor stops standing on the stack the reaper is about to free.
      //
      // Neither is added to the ready queue.
      assert((current->state_ == State::kWaitCommitted) ||
             (current->state_ == State::kTerminating));
    }
  }

  lock.release();

  if (timerNeeded) {
    DbgPrintf("Requesting thread quantum timer %lu", now + kMaxQuantum);
    requestTimer(now + kMaxQuantum);
  }
}

void Thread::setPriority(Priority priority) {
  priority_ = priority;

  // TODO: Deal with rescheduling.
}

void Thread::start() {
  // A compare and exchange rather than a test, because requestTerminate claims a thread that has
  // never run by taking it out of the same state. Exactly one of the two wins: either the thread
  // runs and dies at its first return to ring three, or it is handed straight to the reaper and
  // this reports that there was nothing to start.
  std::underlying_type<State>::type expected = State::kSuspended;
  if (!state_.compare_exchange_strong(expected, State::kReady)) {
    throw InvalidOperationException();
  }

  reference();
  addToRunQueue();
}

void Thread::requestTerminate() {
  terminate_.store(true, std::memory_order_release);

  // The thread asking is one of the threads being asked, whenever a process ends itself. There is
  // nothing to push: it is running, and the flag above is what its own trap return tests. The
  // callers that know they are ending their own process do not even get that far -- they terminate
  // themselves as their next step, rather than briefly returning a dead process to ring three.
  if (this == currentPcb()->currentThread) {
    return;
  }

  // A thread that was created and never started has no reference of its own, is on no run queue and
  // will never reach a trap return, so there is nothing to push it towards one. It is already in
  // the state the reaper waits for, and goes there directly.
  //
  // The exchange is what makes this happen once: two exits racing would otherwise both hand the
  // same thread over.
  std::underlying_type<State>::type suspended = State::kSuspended;
  if (state_.compare_exchange_strong(suspended, State::kTerminated)) {
    process_->removeThread(this);
    reference();
    reapThread(this);
    return;
  }

  // Everything else has to run again before it can die: it may be holding kernel state that only it
  // can unwind. What is left is getting it to a return to ring three, where the flag above is
  // tested.
  //
  // The state dance is Object::wake's, without the wait block bookkeeping -- the thread clears its
  // own blocks when it resumes, and this is an abandoned wait rather than a satisfied one.
retry:
  std::underlying_type<State>::type expected = State::kWaitProcessing;
  if (state_.compare_exchange_strong(expected, State::kWaitAborted) ||
      (expected == State::kWaitAborted) || (expected == State::kReady) ||
      (expected == State::kTerminating) || (expected == State::kTerminated)) {
    return;
  } else if (expected == State::kWaitCommitted) {
    // The wait is committed but the thread is still running. Spin until it is descheduled and the
    // scheduler has moved it to Waiting, which is the point at which it can be woken.
    _mm_pause();
    goto retry;
  }

  expected = State::kWaiting;
  if (state_.compare_exchange_strong(expected, State::kReady)) {
    // Woken with nothing signalled. The wait returns unsatisfied, the system call it is inside
    // unwinds as it would on a timeout, and the trap return is where the thread dies.
    addToRunQueue();
    return;
  }

  // Running, on this processor or another one. Ask the scheduler to run there, so that the thread
  // reaches a trap return promptly rather than whenever it next happens to leave the kernel.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if (pcb(i)->currentThread == this) {
      invokeScheduler(i);
      return;
    }
  }
}

void terminateCurrentThread() { currentPcb()->currentThread->terminateSelf(); }

void Thread::terminateSelf() {
  assert(currentPcb()->currentThread == this);

  // Remove all wait blocks as if a wait is being abandoned.
  processWaitBlocks(true);

  // Terminated threads are in the signalled state.
  signal();

  // Out of the process's list while this thread still holds references, so that a concurrent exit
  // sweeping the list never finds an object that is on its way to zero. Whether this was the last
  // thread is the reaper's question, not this one's: the answer is only true once the reference
  // below has been released, which cannot happen here.
  process_->removeThread(this);

  // Handed over rather than released. What Thread::start referenced was this thread's residency on
  // a run queue and its own execution; the reaper takes that reference over, and everything left to
  // give back -- the kernel stack under this stack pointer, and the address space it is mapped
  // beside -- is freed from somewhere that is not standing on it.
  reapThread(this);

  // Now that all termination tasks are complete, ask to be descheduled. The scheduler moves the
  // state to Terminated once it has switched off this stack, which is what the reaper waits for,
  // and a Terminating thread is never added back to a ready queue.
  state_.store(State::kTerminating, std::memory_order_release);
  invokeScheduler(-1);

  // The scheduler interrupt is what ends this thread, and it cannot be delivered with interrupts
  // off -- which is how the trap return and the exception handlers reach here. Nothing resumes past
  // the halt: this thread is never selected again.
  for (;;) {
    asm volatile("sti; hlt");
  }
}
} // namespace desktop::kernel
