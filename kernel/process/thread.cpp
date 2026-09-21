/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <arch/context.h>
#include <cstdio>
#include <kernel/trace.h>

namespace desktop::kernel {

constexpr uint_fast64_t kMinQuantum = 10000;
constexpr uint_fast64_t kMaxQuantum = 50000;
ThreadQueue *RunQueue[kMaxPriority + 1];
static Spinlock SchedulerLock;

// How long the thread running on a processor has had it.
static uint_fast64_t quantumOf(ProcessorControlBlock *pcb) {
  auto start = pcb->quantumStart.load();
  auto now = getMonotonicTicks();
  return (now > start) ? (now - start) : 0;
}

// Whether anything is queued that could take a processor away from a thread of this priority.
// Anything at or above it can: schedule() preempts the lowest priority thread running anywhere,
// waiting out its quantum only against an equal, and a queue below it is never a reason to
// interrupt it.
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

  Spinlock::Region lock(SchedulerLock);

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

  // The minimum quantum applies between equals and nowhere else.
  //
  // What it is for is two threads of the same priority trading a processor back and forth faster
  // than either of them gets anything done: neither has a claim over the other, so the one holding
  // the processor keeps it for a while and they take turns. A thread that outranks what is running
  // has a claim, and there is no turn to take -- making it wait out the lower priority thread's
  // quantum is strict priority not being strict, by up to kMinQuantum on every single wakeup, which
  // is exactly the delay an interactive thread notices.
  if ((waiting == lowestPriority) && (highestQuantum < kMinQuantum)) {
    // Something is waiting, but no thread has held its processor long enough to be the one to give
    // it up. Ask to be brought back when the longest running of them has, rather than dropping the
    // request: the only other thing that would look again is another thread becoming ready, and the
    // threads already queued here are waiting on exactly this decision.
    //
    // On this processor, which is not the one that has to give a thread up. This asks for the
    // decision above to be made again, and it is made here: the processor that reaches the deadline
    // runs this function, which then interrupts whichever processor it picks. Arming the victim's
    // comparator instead would mean reaching another processor's registers, which nothing can do.
    requestPreemption(getMonotonicTicks() + (kMinQuantum - highestQuantum));
    return;
  }

  invokeScheduler(selected);
}

// A thread onto a run queue, which is the one place that happens.
//
// The links live in the thread, so a thread already on a queue being put on one again overwrites
// them: the first queue loses everything behind it and the thread is on neither. What that looks
// like afterwards is a thread that is ready and never runs, arbitrarily far from whatever queued it
// twice -- so it is worth the pointer test to name the path that did it.
//
// The scheduler lock must be held.
static void enqueue(Thread &thread, uint_fast8_t priority) {
  if (thread.ThreadQueueHook::is_linked()) {
    char message[96];
    snprintf(message, sizeof(message), "Thread %llu was queued while already queued",
             static_cast<unsigned long long>(thread.getId()));
    panic(message);
  }

  RunQueue[priority]->push_back(thread);
}

// Quantum expiry, deferred out of the timer interrupt as internal/kernel.h describes.
static void quantumExpired(void *context) { schedule(); }
static Dpc QuantumExpiredDpc(quantumExpired);

void reschedule() { QuantumExpiredDpc.queue(); }

size_t queuedThreadCount() {
  size_t queued = 0;

  Spinlock::Region lock(SchedulerLock);
  for (auto priority = kMaxPriority; priority >= 0; --priority) {
    queued += RunQueue[priority]->size();
  }

  return queued;
}

Thread::Thread(unsigned id, Process *process, ThreadFunction address, void *context,
               void *entryPoint, void *stackTop)
    : Object(Kind::kBroadcast), context_(context), entryPoint_(entryPoint), function_(address),
      futex_(Semaphore::create(0, INT_MAX)), id_(id), kernelStackBase_(nullptr),
      kernelStackPointer_(nullptr), nvContext_(new NvContext()), priority_(Priority::kNormal),
      process_(process), queuedPriority_(0), threadPointer_(nullptr), timer_(Timer::create()),
      userStackTop_(stackTop), state_(State::kCreating), terminate_(false) {
  kernelStackBase_ =
      reinterpret_cast<uintptr_t *>(reserveMapping(size_t{kMKernelStackPages + 1} * kPageSize));

  commitPages(addPtr(kernelStackBase_, kPageSize), size_t{kMKernelStackPages} * kPageSize,
              MemoryPermissions::kReadWrite);

  kernelStackPointer_ = addPtr(kernelStackBase_, size_t{kMKernelStackPages + 1} * kPageSize - 8);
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
  // here would still be linked into some other object's waiter list, naming a thread that is gone.
  assert(awaiting_.empty());

  // A thread freed while still on a run queue leaves the queue pointing into memory that has been
  // given back, and the next walk of it reads whatever now lives there.
  if (ThreadQueueHook::is_linked()) {
    char message[96];
    snprintf(message, sizeof(message), "Thread %llu was destroyed while on a run queue",
             static_cast<unsigned long long>(id_));
    panic(message);
  }

  if (kernelStackPointer_) {
    decommitPages(addPtr(kernelStackBase_, kPageSize), size_t{kMKernelStackPages} * kPageSize);
  }

  if (kernelStackBase_) {
    freeReservation(kernelStackBase_);
  }
}

Semaphore &Thread::futex() { return *futex_; }

void Thread::addToRunQueue() {
  auto priority = getAbsolutePriority();
  state_ = State::kReady;

  {
    Spinlock::Region lock(SchedulerLock);
    enqueue(*this, priority);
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

ThreadRef Thread::create(const ProcessRef &process, void *entryPoint, void *stackTop,
                         void *argument) {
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
  return addPtr(kernelStackBase_, size_t{kMKernelStackPages + 1} * kPageSize);
}

Thread::Priority Thread::getPriority() { return priority_; }

void Thread::charge(uint64_t microseconds) {
  processorMicroseconds_.fetch_add(microseconds, std::memory_order_relaxed);
  process_->processorMicroseconds_.fetch_add(microseconds, std::memory_order_relaxed);
}

ProcessRef Thread::getProcess() { return process_; }

Thread::State Thread::getState() { return static_cast<State>(state_.load()); }

void Thread::setThreadPointer(void *address) {
  threadPointer_ = address;

  // Take effect now as well as on the next switch: the thread that is setting this is the one
  // running, and it returns to ring three from the system call without going through the scheduler.
  if (this == currentThread()) {
    writeThreadPointer(address);
  }
}

int Thread::processWaitBlocks(bool abandonAll) {
  // One list for every object this walks, delivered once at the end. Giving a count back can be
  // what a watcher of that object was waiting for, and none of that may happen inside the object
  // lock this takes below.
  Object::Notifications pending;

  // Every block comes off its object before any of them is answered for, because taking one off is
  // what settles whether it was signalled: a block no signaller can still reach is a block whose
  // answer will not change. Only then is there a first signalled block to name, and until there is,
  // there is no telling which of the others are counts to give back.
  for (const auto &block : awaiting_) {
    auto object = block->object;
    Spinlock::Region lock(object->lock_);

    if (block->WaiterHook::is_linked()) {
      object->waiters_.erase(Waiters::s_iterator_to(*block));
    }
  }

  // The first block that was signalled, which is the object this wait acquired. There is none when
  // the caller says every block is abandoned: either an object was found already signalled before
  // any of these were registered, and its count was taken there, or nothing was acquired at all.
  const WaitBlock *acquired = nullptr;
  if (!abandonAll) {
    for (const auto &block : awaiting_) {
      if (block->signalled) {
        acquired = block.get();
        break;
      }
    }
  }

  // One object satisfies a wait, and every other object this thread queued for is abandoned -- the
  // ones ahead of it just as much as the ones behind, and all of them when the wait timed out or
  // was abandoned outright. Each of those took a count when it registered that no longer has a
  // waiter behind it, and a count left taken is one the next waiter blocks for and never sees.
  for (const auto &block : awaiting_) {
    auto object = block->object;
    if ((block.get() == acquired) || (object->kind_ != Object::Kind::kCounting)) {
      continue;
    }

    Spinlock::Region lock(object->lock_);

    // A block that was signalled was handed its count by a signaller, so giving that count back has
    // to go back through the signal path: there may be another waiter for it to wake. One that was
    // not signalled was handed nothing, and the count it took when it registered goes straight
    // back.
    if (block->signalled) {
      // The locked form: this is inside the object's own critical section, and the lock is not
      // recursive.
      object->signalLocked(1, INT_MAX, pending);
    } else {
      ++object->signal_;
    }
  }

  // The timer's block carries -1, so a wait that only its deadline satisfied reports a timeout the
  // same way one that acquired nothing at all does.
  int ret = acquired ? acquired->number : -1;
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

  Spinlock::Region lock(SchedulerLock);

  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = &RunQueue[i]->front();
    RunQueue[i]->pop_front();
    break;
  }

  if (!selected && current && (current->state_ == State::kRunning)) {
    return;
  } else if (selected) {
    // Named rather than asserted. A thread on a run queue in any other state is the scheduler
    // having lost track of it, and which state it was in is the whole of what the report is worth:
    // the states differ by who was meant to be moving it next, so the wrong one names the path.
    auto state = selected->state_.load();
    if ((state != State::kReady) && (state != State::kWaitAborted) &&
        (state != State::kWaitProcessing)) {
      char message[96];
      snprintf(message, sizeof(message), "Thread %llu was queued to run in state %u",
               static_cast<unsigned long long>(selected->getId()), static_cast<unsigned>(state));
      panic(message);
    }
  } else {
    selected = currentPcb()->idleThread.get();
  }

  // The incoming thread's quantum starts now, and the outgoing thread is charged for the one that
  // has just ended.
  //
  // Charged here rather than in completeSwitch because this is the only point that holds both ends
  // of it: the clock is already being read to start the next quantum, and by the time the switch
  // completes the start the charge would need has been overwritten. So the accounting costs an
  // exchange where there was a store, two relaxed adds, and no clock read that was not happening
  // anyway.
  auto now = getMonotonicTicks();
  auto start = currentPcb()->quantumStart.exchange(now);

  // A processor reaching its first switch has no quantum behind it, and the difference from zero
  // would charge the whole time since boot to whatever happened to be running.
  if (current && start && (now > start)) {
    auto elapsed = now - start;

    // The idle thread belongs to the system process, so charging it there would have an idle
    // machine reporting the kernel as consuming all of it. It goes to the processor instead, which
    // is also the shape of the question being asked: how much of this processor is doing nothing.
    if (current == currentPcb()->idleThread.get()) {
      currentPcb()->idleMicroseconds.fetch_add(elapsed, std::memory_order_relaxed);
    } else {
      current->charge(elapsed);
    }
  }

  // Do not transition special states (such as wait) to running.
  if (selected->state_ == State::kReady) {
    selected->state_ = State::kRunning;
  }

  currentPcb()->currentThread = selected;

  // What a reader of another processor's control block is allowed to look at. kIdleProcessor rather
  // than the system process's identity, because an idle processor and a processor running a kernel
  // thread are different answers and only the second is time the kernel spent.
  auto incoming = (selected == currentPcb()->idleThread.get())
                      ? uint64_t{desktop::kIdleProcessor}
                      : uint64_t{selected->process()->getId()};
  currentPcb()->runningProcessId.store(incoming, std::memory_order_relaxed);

  // What no program can say about itself: which thread this processor is about to run. It is what
  // turns a set of spans into a picture, because a span waiting on another process and a span
  // computing look identical until something says the thread was not on a processor.
  //
  // On the clock read above rather than one of its own, which is the trade the processor time
  // beside it already makes: the record costs an append to this processor's buffer and nothing
  // else.
  if (traceEnabled(TraceCategory::kSched)) {
    traceRecord(TraceKind::kSwitch, TraceCategory::kSched, nullptr, selected->getId(), incoming,
                now);
  }

  // Point the task state segment at the incoming thread's kernel stack, so that a later trap out of
  // user mode lands on the right one.
  setKernelStack(selected->kernelStackTop());

  // Restore the incoming thread's fs base. It is a processor register rather than part of the trap
  // frame, so nothing else puts it back, and a user thread that returned to ring three with another
  // thread's fs would read that thread's errno and stack guard. Kernel threads never dereference
  // fs, so zero is the right thing for them rather than a value to be skipped.
  writeThreadPointer(selected->threadPointer_);

  // Load the incoming thread's address space. The upper half is shared and global, so the switch
  // only costs the outgoing process's user translations -- and nothing at all when the two threads
  // belong to the same process, which is the common case.
  auto process = selected->process_.get();
  if (process != currentPcb()->currentProcess) {
    currentPcb()->currentProcess = process;
    currentPcb()->pageDirectory = process->getPageDirectory();
    switchAddressSpace(currentPcb()->pageDirectory);
  }

  // And whatever I/O ports it holds. Outside the test above rather than inside it, because a
  // processor can be started while its control block already names the process it is about to run:
  // there would then be no change to notice, and the ports would stay shut for the life of the
  // thread. It costs two loads when neither process holds any, which is every switch but a
  // driver's.
  setIoPortPermissions(process);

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
  Thread *reapable = nullptr;

  {
    Spinlock::Region lock(SchedulerLock);

    switch (previous->state_.load()) {
    case State::kRunning:
      // Preempted with work left to do, so it goes back on a queue to be run again.
      previous->state_ = State::kReady;

      // Except an idle thread, which belongs to one processor and is reached through its control
      // block rather than through a queue. On a shared queue another processor could take it and
      // run it on the kernel stack this one idles on, and both would be standing on it.
      if (previous != currentPcb()->idleThread.get()) {
        enqueue(*previous, previous->getAbsolutePriority());
      }
      break;

    case State::kWaitAborted:
    case State::kWaitProcessing:
      // Threads that are processing or aborting a wait may be preempted and rescheduled, but their
      // state belongs to the wait and must not change.
      enqueue(*previous, previous->getAbsolutePriority());
      break;

    case State::kWaitCommitted: {
      // Publish stack ownership atomically with respect to a signal aborting the commit.
      // Before Waiting the switch owns enqueueing; afterwards the waker owns it.
      uint32_t expected = State::kWaitCommitted;
      if (!previous->state_.compare_exchange_strong(expected, State::kWaiting)) {
        assert(expected == State::kWaitAborted);
        enqueue(*previous, previous->getAbsolutePriority());
      }
      break;
    }

    case State::kTerminating:
      // The moment the processor stops standing on the stack the reaper is about to free, which is
      // also the moment the reaper may have it. Handing it over anywhere earlier would give the
      // reaper a thread that still has instructions to run, and the reaper would have to wait for
      // it -- which on one processor is a thread at passive level waiting for another thread to be
      // scheduled, and it is the reaper's own priority that keeps it from being.
      previous->state_.store(State::kTerminated, std::memory_order_release);
      reapable = previous;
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

  // Outside the scheduler lock, because handing a thread over signals a semaphore: that wakes the
  // reaper, which puts it on a run queue, which takes the lock this has just given up.
  if (reapable) {
    reapThread(reapable);
  }

  // This processor's own deadline for the thread it has just taken on, armed on this processor's
  // own comparator. Nothing else has to reach it and no other processor is interrupted for it.
  if (timerNeeded) {
    requestPreemption(getMonotonicTicks() + kMaxQuantum);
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
    if (state_.compare_exchange_strong(expected, State::kWaitAborted)) {
      return;
    }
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

  {
    // Everything below gives memory back rather than taking it, and a thread that is ending because
    // the machine ran out is the one case where it has to be able to. Closed before the thread is
    // descheduled, which it does not return from.
    MemoryReserve::Region reserve;

    // Remove all wait blocks as if a wait is being abandoned.
    processWaitBlocks(true);

    // Terminated threads are in the signalled state.
    signal();
  }

  // Now that all termination tasks are complete, ask to be descheduled. A Terminating thread is
  // never added back to a ready queue, and the scheduler hands it to the reaper once it has
  // switched off this stack -- see completeSwitch, which is the only place that may, because
  // everything the reaper does to a thread is unsafe while a processor is still standing on it.
  //
  // The reference Thread::start took travels with it. It stood for this thread's residency on a run
  // queue and its own execution, and everything left to give back -- the kernel stack under this
  // stack pointer, and the address space it is mapped beside -- is freed from somewhere that is not
  // standing on it. The thread also stays in the process's list until the reaper takes it out,
  // which is what keeps the process from being taken apart while the scheduler still has to load
  // its page directory to run the instructions below.
  state_.store(State::kTerminating, std::memory_order_release);
  invokeScheduler(-1);

  // The scheduler interrupt is what ends this thread, and it cannot be delivered with interrupts
  // off -- which is how the trap return and the exception handlers reach here. Nothing resumes past
  // the wait: this thread is never selected again.
  idleForever();
}
} // namespace desktop::kernel
