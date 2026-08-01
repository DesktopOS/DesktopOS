/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread object
 *   Desktop Kernel Core Component
 **********************************************************/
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

  //
  // If the current processor does not have a thread, schedule on this processor.
  //
  if (!currentPcb()->CurrentThread) {
    invokeScheduler(-1);
    return;
  }

  Lock::Region lock(SchedulerLock);

  for (auto priority = kMaxPriority; priority >= 0; --priority) {
    if (RunQueue[priority]->empty()) {
      continue;
    }

    //
    // Find the lowest priority thread currently running on any processor and update all quanta.
    //
    for (auto i = 0; i < processorCount(); ++i) {
      lowestPriority = std::min(pcb(i)->CurrentThread->getAbsolutePriority(), lowestPriority);
      updateQuantum(pcb(i));
    }

    //
    // If all processors are running higher priority threads, there is nothing left to do.
    //
    if (lowestPriority > priority) {
      return;
    }

    //
    // Find the thread with the longest quantum.
    //
    for (auto i = 0; i < processorCount(); ++i) {
      if ((pcb(i)->CurrentThread->getAbsolutePriority() == lowestPriority) &&
          (pcb(i)->Quantum >= highestQuantum)) {
        highestQuantum = pcb(i)->Quantum;
        selected = i;
      }
    }
  }

  lock.release();

  //
  // No thread has run long enough to be preempted.
  //
  if (highestQuantum < kMinQuantum) {
    return;
  }

  invokeScheduler(selected);
}

Thread::Thread(unsigned id, ThreadFunction address, void *context)
    : Object("/System/Processes/" + std::to_string(currentPcb()->CurrentProcess->getId()) + "/" +
                 std::to_string(id),
             InternalFlags::kWaitableNotify),
      m_context(context), m_function(address), m_id(id), m_kernelStackBase(nullptr),
      m_kernelStackPointer(nullptr), m_nvContext(new NvContext()), m_priority(Priority::kNormal),
      m_process(currentPcb()->CurrentProcess), m_queuedPriority(0), m_timer(Timer::Create()),
      m_userStackBase(nullptr), m_userStackPointer(nullptr), m_state(State::kCreating),
      m_terminate(false) {
  //
  // The process reference is released when the thread is destructed.
  //
  m_process->reference();

  m_kernelStackBase =
      reinterpret_cast<uintptr_t *>(reserveMapping((kMKernelStackPages + 1) * kPageSize));

  commitPages(addPtr(m_kernelStackBase, kPageSize), kMKernelStackPages * kPageSize,
              MemoryPermissions::kReadWrite);

  m_kernelStackPointer = addPtr(m_kernelStackBase, (kMKernelStackPages + 1) * kPageSize - 8);
  prepareKernelStack();

  m_queuedPriority = getAbsolutePriority();

  if (address == idleThread) {
    //
    // The idle thread is never explicitly started.
    //
    m_state = State::kReady;
  } else {
    m_state = State::kSuspended;
  }

  initializationComplete();
}

Thread::~Thread() {
  if (m_kernelStackPointer) {
    decommitPages(addPtr(m_kernelStackBase, kPageSize), kMKernelStackPages * kPageSize);
  }

  if (m_kernelStackBase) {
    freeReservation(m_kernelStackBase, (kMKernelStackPages + 1) * kPageSize);
  }
}

void Thread::addToRunQueue() {
  auto priority = getAbsolutePriority();
  m_state = State::kReady;

  {
    Lock::Region lock(SchedulerLock);
    RunQueue[priority]->push_back(this);
  }

  schedule();
}

ThreadRef Thread::Create(ThreadFunction address, void *context) {
  if (!address) {
    throw InvalidParameterException();
  }

  return (new Thread(NextId++, address, context))->makeShared<Thread>();
}

ThreadRef Thread::current() { return currentPcb()->CurrentThread->makeShared<Thread>(); }

uint_fast8_t Thread::getAbsolutePriority() {
  auto priority =
      static_cast<int_fast8_t>(m_process->getPriority()) + static_cast<int_fast8_t>(m_priority);

  priority = std::max(priority, 0);
  priority = std::min(priority, 8);
  return priority;
}

handle Thread::getId() { return m_id; }

Thread::Priority Thread::getPriority() { return m_priority; }

ProcessRef Thread::getProcess() { return m_process; }

Thread::State Thread::getState() { return static_cast<State>(m_state.load()); }

void Thread::prepareKernelStack() {
  //
  // The top of the stack after returning from the trap is 16 bytes from the top of the stack.
  //
  uintptr_t top = reinterpret_cast<uintptr_t>(m_kernelStackPointer - 1);

  //
  // Erase top of stack where execution will begin.
  //
  *m_kernelStackPointer-- = 0;
  *m_kernelStackPointer-- = 0;

  //
  // Align stack pointer down to 16 byte alignment.
  //
  --m_kernelStackPointer;

  //
  // Allocate trap frame on stack.
  //
  TrapFrame *frame;
  m_kernelStackPointer -= sizeof(*frame) / sizeof(uintptr_t);

  //
  // Clear trap frame.
  //
  frame = reinterpret_cast<TrapFrame *>(m_kernelStackPointer);
  memset(frame, 0, sizeof(*frame));

  //
  // Thread execution begins with rsp 16 bytes from the top of the stack.
  //
  frame->Rsp = top;

  //
  // CPUID, IF, and reserved 1 in bit 1.
  //
  frame->Rflags = 0x200202;

  //
  // Kernel code segment.
  //
  frame->Cs = 8;
  frame->Rip = reinterpret_cast<uintptr_t>(kernelThreadStart);
}

int Thread::processWaitBlocks(bool aborted) {
  int ret = -1;
  for (auto itr = m_awaiting.begin(); itr != m_awaiting.end(); ++itr) {
    auto block = *itr;
    auto object = block->Object;

    {
      Lock::Region lock(object->m_lock);

      //
      // Erase the wait block from the object waiters list (if it hasn't been already).
      //
      object->m_waiters.erase(block);

      //
      // If this is an aborted wait (meaning we will not be acquiring the object), increment
      // the signal. If the object signalled this wait block (and this can be examined
      // atomically since the object lock is held), call Signal so that an additional waiter
      // can be released. If not signalled, this thread had no ownership, so simply increment
      // the signal count.
      //
      if (aborted && (object->m_flags & InternalFlags::kWaitableSync)) {
        if (block->Signalled) {
          object->signal();
        } else {
          ++object->m_signal;
        }
      }
    }

    //
    // If this is the lowest index signalled object, it is the one for which the wait will be
    // satisfied. Set aborted to true to signify that all other object waits must be abandoned.
    //
    if (block->Signalled && (ret == -1)) {
      ret = block->Number;
      aborted = true;
    }
  }

  m_awaiting.clear();

  //
  // The state may have been WaitAborted.
  //
  m_state = State::kRunning;
  return ret;
}

void Thread::selectThread() {
  Thread *current = currentPcb()->CurrentThread;
  Thread *selected = nullptr;
  bool timerNeeded = false;

  Lock::Region lock(SchedulerLock);
  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = RunQueue[i]->front();
    RunQueue[i]->pop_front();

    //
    // If there are other threads at the current priority waiting to run, set a timer to
    // ensure that the thread is preempted.
    //
    if (RunQueue[i]->size()) {
      timerNeeded = true;
    }

    break;
  }

  int oldPriority;
  if (current) {
    oldPriority = current->getAbsolutePriority();
  }

  if (!selected && current && (current->m_state == State::kRunning)) {
    return;
  } else if (selected) {
    assert((selected->m_state == State::kReady) || (current->m_state == State::kWaitAborted) ||
           (current->m_state == State::kWaitProcessing));
  } else {
    selected = currentPcb()->IdleThread.get();
  }

  //
  // Reset quantum information since a new thread has been selected. The order is very important
  // since this information can be updated externally (e.g. by the timer handler).
  //
  auto now = getMonotonicTicks();
  currentPcb()->LastQuantumTick = now;
  currentPcb()->Quantum = 0;

  //
  // Do not transition special states (such as wait) to running.
  //
  if (selected->m_state == State::kReady) {
    selected->m_state = State::kRunning;
  }

  currentPcb()->CurrentThread = selected;
  lock.release();

  if (current) {
    if (current->m_state == State::kRunning) {
      //
      // Set the previous thread to the Ready state and add it to the queue so that it can run
      // again.
      //
      current->m_state = State::kReady;
      RunQueue[oldPriority]->push_back(current);
    } else if ((current->m_state == State::kWaitAborted) ||
               (current->m_state == State::kWaitProcessing)) {
      //
      // Threads that are processing or aborting a wait may be preempted and rescheduled, but
      // their state must not change.
      //
      RunQueue[oldPriority]->push_back(current);
    } else {
      //
      // A WaitCommitted thread transitions to Waiting once it is fully descheduled. This must
      // happen in the interrupt handler once the stack has been switched.
      //
      // A Terminated thread is not added to the ready queue.
      //
      assert((current->m_state == State::kWaitCommitted) ||
             (current->m_state == State::kTerminated));
    }
  }

  if (timerNeeded) {
    DbgPrintf("Requesting thread quantum timer %lu", now + kMaxQuantum);
    requestTimer(now + kMaxQuantum);
  }
}

void Thread::setPriority(Priority priority) {
  m_priority = priority;

  //
  // TODO: Deal with rescheduling.
  //
}

void Thread::start() {
  if (m_state != State::kSuspended) {
    throw InvalidOperationException();
  }

  reference();
  addToRunQueue();
}

void Thread::terminate() {
  m_terminate = true;

  assert(m_state != State::kCreating);
}

void Thread::terminateSelf() {
  assert(currentPcb()->CurrentThread == this);

  //
  // Remove all wait blocks as if a wait is being abandoned.
  //
  processWaitBlocks(true);

  //
  // Terminated threads are in the signalled state.
  //
  signal();
  close();

  //
  // Now that all termination tasks are complete, set the state to terminated. When the thread is
  // descheduled, the thread will not be added to a ready queue.
  //
  m_state.store(State::kTerminated, std::memory_order_release);
  invokeScheduler(-1);
}
} // namespace desktop::kernel
