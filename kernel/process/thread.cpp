/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <emmintrin.h>
// For writeMsr and kIA32FsBase, which the thread pointer is kept in.
#include <arch/context.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <arch/msr.h>

namespace desktop::kernel {

constexpr uint_fast64_t kMinQuantum = 10000;
constexpr uint_fast64_t kMaxQuantum = 50000;
std::deque<Thread *> *RunQueue[kMaxPriority + 1];
static Spinlock SchedulerLock;

// How long the thread running on a processor has had it.
static uint_fast64_t quantumOf(ProcessorControlBlock *pcb) {
  auto start = pcb->quantumStart.load();
  auto now = getMonotonicTicks();
  return (now > start) ? (now - start) : 0;
}

// Whether anything is queued that could take a processor away from a thread of this priority.
// Anything at or above it can: schedule() preempts the lowest priority thread running anywhere once
// its quantum is up, and a queue below it is never a reason to interrupt it.
//
// The scheduler lock must be held.
static bool preemptionPending(int priority) {
  for (auto i = kMaxPriority; i >= priority; --i) {
    if (!RunQueue[i]->empty()) {
      return true;
    }
  }

  return false;
}

// Whether a processor is sitting in its idle thread. A processor that has not reached its first
// switch has neither, and comparing the two nulls would call it idle and send it an interrupt it is
// not yet able to take.
static bool isIdle(ProcessorControlBlock *pcb) {
  return pcb->currentThread && (pcb->currentThread == pcb->idleThread.get());
}

static void schedule() {
  uint_fast8_t lowestPriority = UINT_FAST8_MAX;
  uint_fast64_t highestQuantum = 0;
  size_t queued = 0;
  int selected = -1;

  // Nothing is running on this processor yet, which is only the case while it is being started: the
  // run queue is still being built and the scheduler has never been asked to run. Whoever is
  // building it asks once when it is done, so that queueing a second thread is possible -- a kick
  // from here would hand the processor over on the first one and never come back to queue the rest.
  if (!currentPcb()->currentThread) {
    return;
  }

  Lock::Region lock(SchedulerLock);

  // The highest priority queue with anything in it, which is what every decision below is made
  // against: a lower queue is never a reason to interrupt a thread the higher one could not.
  int waiting = -1;
  for (auto priority = kMaxPriority; priority >= 0; --priority) {
    queued += RunQueue[priority]->size();

    if ((waiting == -1) && !RunQueue[priority]->empty()) {
      waiting = priority;
    }
  }

  // Nothing is waiting for a processor, so there is nothing to take one away from.
  if (waiting == -1) {
    return;
  }

  // Idle processors first, and without regard to the quantum below. An idle thread has nothing to
  // lose by being interrupted, so there is no thrashing for that quantum to prevent -- waiting it
  // out would leave a processor halted with work already queued. Preferring them also keeps a
  // processor doing real work from being the one interrupted while another sits in a halt.
  //
  // As many as there is work for, rather than the first one found. Each of these is one thread's
  // wakeup, and stopping early would leave the rest of them halted until something asked again.
  uint_fast64_t idleProcessors = 0;
  size_t woken = 0;
  for (uint_fast32_t i = 0; (i < processorCount()) && (woken < queued); ++i) {
    if (isIdle(pcb(i))) {
      idleProcessors |= uint_fast64_t{1} << i;
      ++woken;
    }
  }

  if (idleProcessors) {
    lock.release();

    for (; idleProcessors; idleProcessors &= idleProcessors - 1) {
      invokeScheduler(__builtin_ctzl(idleProcessors));
    }

    return;
  }

  // Find the lowest priority thread currently running on any processor. A processor is counted
  // from the moment it is allocated, which is before it is started, so one that has not yet
  // reached its first switch has nothing running on it and nothing to preempt.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if (!pcb(i)->currentThread) {
      continue;
    }

    lowestPriority = std::min(pcb(i)->currentThread->getAbsolutePriority(), lowestPriority);
  }

  // If all processors are running higher priority threads, there is nothing left to do.
  if (lowestPriority > waiting) {
    return;
  }

  // Of those, the one that has had its processor longest.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if (pcb(i)->currentThread && (pcb(i)->currentThread->getAbsolutePriority() == lowestPriority) &&
        (quantumOf(pcb(i)) >= highestQuantum)) {
      highestQuantum = quantumOf(pcb(i));
      selected = i;
    }
  }

  lock.release();

  if (selected == -1) {
    return;
  }

  // Something is waiting, but no thread has held its processor long enough to be the one to give it
  // up. Ask to be brought back when the longest running of them has, rather than dropping the
  // request: the only other thing that would look again is another thread becoming ready, and the
  // threads already queued here are waiting on exactly this decision.
  if (highestQuantum < kMinQuantum) {
    requestTimer(getMonotonicTicks() + (kMinQuantum - highestQuantum));
    return;
  }

  invokeScheduler(selected);
}

// Quantum expiry, deferred out of the timer interrupt as internal/kernel.h describes.
static void quantumExpired(void *context) { schedule(); }
static Dpc QuantumExpiredDpc(quantumExpired);

void reschedule() { QuantumExpiredDpc.queue(); }

Thread::Thread(unsigned id, Process *process, ThreadFunction address, void *context,
               void *entryPoint, void *stackTop)
    : Object(InternalFlags::kWaitableNotify), context_(context), entryPoint_(entryPoint),
      function_(address), futex_(Semaphore::create(0, INT_MAX)), id_(id), kernelStackBase_(nullptr),
      kernelStackPointer_(nullptr), nvContext_(new NvContext()), priority_(Priority::kNormal),
      process_(process), queuedPriority_(0), threadPointer_(nullptr), timer_(Timer::create()),
      userStackTop_(stackTop), state_(State::kCreating), terminate_(false) {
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

Semaphore &Thread::futex() { return *futex_; }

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

  auto thread = (new Thread(NextId++, currentProcess(), address, context, nullptr, nullptr))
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

ThreadRef Thread::current() { return currentThread()->makeShared<Thread>(); }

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
  if (this == currentThread()) {
    writeMsr(kIA32FsBase, reinterpret_cast<uint64_t>(address));
  }
}

int Thread::processWaitBlocks(bool aborted) {
  int ret = -1;

  // One list for every object this walks, delivered once at the end. Giving a count back can be
  // what a watcher of that object was waiting for, and none of that may happen inside the object
  // lock this takes below.
  Object::Notifications pending;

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
          // The locked form: this is inside the object's own critical section, and the lock is not
          // recursive.
          object->signalLocked(1, INT_MAX, pending);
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

  // Every way out of a wait comes through here, which is why the timeout is taken back here. A wait
  // satisfied before its deadline would otherwise leave this thread's timer armed, and the next
  // wait it makes would be one arming a timer that is already counting down to an answer nobody
  // is waiting for.
  timer_->cancel();

  // The state may have been WaitAborted.
  state_ = State::kRunning;

  // With no object lock held, which is the whole reason they were collected rather than delivered
  // where they were produced.
  pending.flush();
  return ret;
}

void Thread::selectThread() {
  Thread *current = currentPcb()->currentThread;
  Thread *selected = nullptr;

  Lock::Region lock(SchedulerLock);
  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = RunQueue[i]->front();
    RunQueue[i]->pop_front();
    break;
  }

  if (!selected && current && (current->state_ == State::kRunning)) {
    return;
  } else if (selected) {
    assert((selected->state_ == State::kReady) || (selected->state_ == State::kWaitAborted) ||
           (selected->state_ == State::kWaitProcessing));
  } else {
    selected = currentPcb()->idleThread.get();
  }

  // The incoming thread's quantum starts now.
  currentPcb()->quantumStart = getMonotonicTicks();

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

  // Nothing is done with the outgoing thread here. This processor is still standing on its kernel
  // stack -- the call frame this function is executing in is on it, and so is the return into the
  // scheduler stub -- so a thread put back on a run queue now could be picked up by another
  // processor and resumed on the stack this one is using. It is handed to completeSwitch, which the
  // stub calls once the incoming stack pointer is loaded.
  currentPcb()->previousThread = current;

  lock.release();
}

void Thread::completeSwitch() {
  auto previous = currentPcb()->previousThread;
  currentPcb()->previousThread = nullptr;

  // Nothing was switched away from, which is the idle thread being selected again because there is
  // still nothing to run. It is both the outgoing and the incoming thread, so publishing it would
  // move it out of the state it is currently running in.
  if (!previous || (previous == currentPcb()->currentThread)) {
    return;
  }

  bool idleWithWork = false;
  bool timerNeeded = false;

  {
    Lock::Region lock(SchedulerLock);

    switch (previous->state_.load()) {
    case State::kRunning:
      // Preempted with work left to do, so it goes back on a queue to be run again.
      previous->state_ = State::kReady;

      // Except an idle thread, which belongs to one processor and is reached through its control
      // block rather than through a queue. On a shared queue another processor could take it and
      // run it on the kernel stack this one idles on, and both would be standing on it.
      if (previous != currentPcb()->idleThread.get()) {
        RunQueue[previous->getAbsolutePriority()]->push_back(previous);
      }
      break;

    case State::kWaitAborted:
    case State::kWaitProcessing:
      // Threads that are processing or aborting a wait may be preempted and rescheduled, but their
      // state belongs to the wait and must not change.
      RunQueue[previous->getAbsolutePriority()]->push_back(previous);
      break;

    case State::kWaitCommitted:
      // Fully descheduled, which is what a signaller spinning on this state is waiting for.
      previous->state_.store(State::kWaiting, std::memory_order_release);
      break;

    case State::kTerminating:
      // The moment the processor stops standing on the stack the reaper is about to free.
      previous->state_.store(State::kTerminated, std::memory_order_release);
      break;

    default:
      assert(false);
    }

    // If anything is waiting that could take this processor back, ask for a timer so that the
    // incoming thread is preempted when its quantum is up rather than holding on until something
    // else happens to become ready. Asked after the outgoing thread is back on its queue, which is
    // what makes a switch between two threads of the same priority count.
    timerNeeded = preemptionPending(currentPcb()->currentThread->getAbsolutePriority());

    // This processor is about to halt with work already on a queue. The incoming thread was chosen
    // before the outgoing one was put back, so the queue this processor found empty is not empty
    // any more, and nothing else is going to notice.
    idleWithWork = timerNeeded && isIdle(currentPcb());
  }

  if (timerNeeded) {
    requestTimer(getMonotonicTicks() + kMaxQuantum);
  }

  // Asked here rather than left to the timer above, which would halt the processor for a quantum
  // with a runnable thread queued. The scheduler sends this processor back through selectThread.
  if (idleWithWork) {
    schedule();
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
  if (this == currentThread()) {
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

void terminateCurrentThread() { currentThread()->terminateSelf(); }

void Thread::terminateSelf() {
  assert(currentThread() == this);

  // Remove all wait blocks as if a wait is being abandoned.
  processWaitBlocks(true);

  // Terminated threads are in the signalled state.
  signal();

  // The thread stays in the process's list until the reaper takes it out, which is what keeps the
  // process from being taken apart before this thread has finished with it: there are instructions
  // left to run below, and the scheduler has to load this process's page directory to reach them.
  //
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
