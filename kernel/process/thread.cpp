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

// The slice each latency class asks for, in microseconds. Policy rather than interface: these are
// the numbers kernel/scheduling-design.md starts from, and the wake path they have to be worth
// paying for is eight microseconds, so even the shortest of them is two orders of magnitude clear
// of what a switch costs.
constexpr uint_fast64_t kInteractiveSlice = 1000;
constexpr uint_fast64_t kNormalSlice = 3000;
constexpr uint_fast64_t kBackgroundSlice = 9000;

ThreadQueue *RunQueue[kMaxPriority + 1];
static Spinlock SchedulerLock;

// One level's share of a processor, which the threads competing at that level divide between them.
//
// Strict priority still separates the levels: a level with anything in it is served before any
// level below it, because the kernel's own threads depend on that. The reaper is above everything
// that can make work for it so that memory comes back before whatever freed it runs again, and the
// reclaim sweep is below everything that runs because somebody asked for something so that it
// cannot take time from the fault it is trying to help. Fairness is what happens *within* a level,
// which is where nearly every thread in the system is -- see kernel/scheduling-design.md.
struct FairLevel {
  // This level's virtual clock. It advances by the service delivered divided by the number of
  // threads dividing it, so a thread that has had exactly its share sits exactly here.
  uint64_t virtualTime;

  // Service delivered that was too small to divide, kept so that it is not lost. Without it the
  // clock falls behind by most of a microsecond per switch, and a clock that falls behind is one
  // that eventually calls nothing eligible.
  uint64_t undivided;

  // Threads counted against this level: every thread that is ready or running here. The running one
  // counts, because it is dividing the processor with the rest of them.
  uint_fast32_t competitors;
};

static FairLevel Fair[kMaxPriority + 1];

static uint_fast64_t sliceOf(Thread::Latency latency) {
  switch (latency) {
  case Thread::Latency::kInteractive:
    return kInteractiveSlice;
  case Thread::Latency::kBackground:
    return kBackgroundSlice;
  default:
    return kNormalSlice;
  }
}

// Whether this thread has had no more than its share of its level, which is what makes it a
// candidate. A thread whose virtual runtime has not passed its level's virtual time is owed time.
//
// The scheduler lock must be held.
bool Thread::eligible(const Thread &thread) {
  return thread.virtualRuntime_ <= Fair[thread.fairLevel_].virtualTime;
}

// Which thread a level should run next: of those owed time, the one whose slice ends soonest.
//
// The fallback matters. Virtual time is divided and so is approximate, and a level whose clock has
// fallen a little behind every thread in it would have nothing eligible and a queue full of threads
// -- so when nothing is owed time, the earliest deadline is taken anyway. A processor never idles
// with work queued because of arithmetic.
//
// A walk rather than a tree. The design calls for an augmented tree at O(log n), and that is the
// right structure for hundreds of runnable threads; this system runs single digits, where the walk
// is both faster and very much easier to be sure of. The tree is the change to make when a level
// routinely holds more than a handful -- the policy above it does not change.
//
// The scheduler lock must be held.
Thread *Thread::pickFair(int level) {
  Thread *best = nullptr;
  bool bestEligible = false;

  for (auto &thread : *RunQueue[level]) {
    auto owed = eligible(thread);

    // Anything owed time beats anything that is not, and between two of a kind the nearer deadline
    // wins.
    if (!best || (owed && !bestEligible) ||
        ((owed == bestEligible) && (thread.virtualDeadline_ < best->virtualDeadline_))) {
      best = &thread;
      bestEligible = owed;
    }
  }

  return best;
}

// How long the thread running on a processor has had it since it was switched in.
static uint_fast64_t quantumOf(ProcessorControlBlock *pcb) {
  auto start = pcb->quantumStart.load();
  auto now = getMonotonicTicks();
  return (now > start) ? (now - start) : 0;
}

// Which level a thread is queued at, which while it is competing is the level it joined rather than
// whatever its priority says now. A priority changed underneath a competing thread must not move it
// to a queue it was never counted against, or the count and the queue disagree and a level ends up
// dividing a processor between threads that are not in it.
//
// The scheduler lock must be held.
int Thread::levelOf(Thread &thread) {
  return thread.competing_ ? thread.fairLevel_ : static_cast<int>(thread.getAbsolutePriority());
}

// Whether anything is queued that could take a processor away from a thread of this level. Anything
// at or above it can: schedule() preempts the lowest level running anywhere, weighing slices only
// against an equal, and a queue below it is never a reason to interrupt it.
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

void Thread::schedule() {
  uint_fast8_t lowestPriority = UINT_FAST8_MAX;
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

  // Of those, the one with least claim to the processor it is on: a thread that has already used
  // the slice it was given before one that still has slice left, and between two of a kind
  // whichever has taken the most of the level so far.
  //
  // Service taken rather than the deadline. A thread that has overrun by a long way still carries
  // the deadline it was given when its slice began, which is old and therefore early, so ranking
  // victims by a late deadline picks the thread most recently given a turn and leaves alone the one
  // that never gave one up -- which is how a processor ends up held by a single thread for as long
  // as it cares to run.
  bool victimSpent = false;
  uint64_t victimService = 0;
  uint64_t victimDeadline = 0;
  uint64_t victimRemaining = 0;
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    auto *running = pcb(i)->currentThread;
    if (!running || (running->getAbsolutePriority() != lowestPriority)) {
      continue;
    }

    // The time it has had since it was switched in, which is not in its virtual runtime yet: that
    // is brought up to date when a thread is switched *off* a processor, so a running thread's own
    // figure is always as of the moment it started. Asking without this addition is asking whether
    // the thread had used up its slice by the time it was given one, which it never had -- so
    // nothing was ever spent, nothing was ever preempted for it, and a processor kept one thread
    // for as long as it cared to run.
    auto had = running->virtualRuntime_ + quantumOf(pcb(i));
    auto spent = had >= running->virtualDeadline_;
    if ((selected == -1) || (spent && !victimSpent) ||
        ((spent == victimSpent) && (had >= victimService))) {
      victimSpent = spent;
      victimService = had;
      victimDeadline = running->virtualDeadline_;
      victimRemaining = spent ? 0 : (running->virtualDeadline_ - had);
      selected = i;
    }
  }

  if (selected == -1) {
    return;
  }

  // Whether the best thread waiting really should take that processor.
  //
  // Above the victim's level there is nothing to weigh: strict priority separates the levels, so it
  // goes now. At the victim's own level the two are dividing one processor, and what settles it is
  // whose slice ends sooner -- a thread that is owed time and would finish sooner than the one
  // running takes over, and otherwise the running thread keeps the processor until its slice is up.
  //
  // That is what replaces a fixed minimum quantum. The old rule made every wakeup at a thread's own
  // level wait out a tenth of the running thread's slice or more, whatever either of them was for.
  // This one asks the question the slice was chosen to answer, so a thread that asked for a short
  // slice is served promptly and one that asked for a long one is not interrupted for nothing.
  //
  // A victim that has already spent its slice is the case that has to go through whatever the
  // deadlines say. Its turn is over, and the thread to run next is whichever selection picks --
  // which is how a thread that asked for a long slice is served at all: its deadline is far off by
  // construction, so a rule that only ever preempted for a nearer one would leave it queued behind
  // threads that keep renewing theirs, for as long as they cared to keep running.
  if ((waiting == lowestPriority) && !victimSpent) {
    auto *candidate = pickFair(waiting);

    if (!candidate || (candidate->virtualDeadline_ >= victimDeadline)) {
      // Nothing worth interrupting for yet, so ask to be brought back when the victim's slice ends
      // rather than dropping the request. The victim may have no timer of its own: completeSwitch
      // arms one only when something was already queued, and a thread handed a processor at a
      // moment when nothing was waiting is never timed at all. Left here, the threads in the queue
      // would be waiting on a decision that nothing was going to make again.
      //
      // On this processor, for the reason the wakeup case gives: a comparator belongs to the
      // processor that owns it, and the decision is made here before anything is interrupted.
      requestPreemption(getMonotonicTicks() + victimRemaining);
      return;
    }
  }

  lock.release();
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

// A thread starting to compete for a level, which is every transition into ready from something
// that was not already competing: being started, and being woken from a wait.
//
// The virtual runtime is carried forward but never moved back, so sleeping earns nothing. A thread
// that is behind -- owed time it did not take -- gives that up here rather than banking it, because
// a thread that could bank it could sleep in a loop and collect an arbitrary claim on a processor.
// A thread that is ahead keeps the debt, which is what stops the same loop from clearing one.
//
// Low latency does not come from that credit. It comes from the slice, which sets how near the
// deadline is and so how soon selection comes back -- entitlement and latency kept apart, which is
// the whole point of doing it this way.
//
// The scheduler lock must be held.
void Thread::joinFair(Thread &thread, int level) {
  assert(!thread.competing_);

  // Virtual runtime only means anything against the clock it was measured on. Every level runs its
  // own, at a rate set by how many threads are dividing that level, so a thread arriving from
  // somewhere else brings a number that says nothing here -- and a thread whose old level ran
  // faster would arrive looking like it had taken far more than its share and be left ineligible
  // for as long as it took this level's clock to catch up, which is to say starved.
  if (thread.fairLevel_ == level) {
    // The level it left, so it comes back where it was -- but no further behind the clock than one
    // slice, and debt it ran up is kept.
    //
    // That bound is the whole of how a wakeup gets served promptly. Being a little behind the clock
    // is what puts a thread's deadline in front of the deadline of whatever is running: a thread
    // already on a processor was eligible when it was chosen, so its own deadline is at most a
    // slice past the clock, and a waking thread pinned exactly *to* the clock can therefore never
    // be preferred to it. Pinned there, nothing woken ever preempts anything, and every reply waits
    // for the slice of whichever thread sent it -- which on one processor is every message in the
    // system arriving a slice late.
    //
    // One slice and no more, because unbounded this is an entitlement machine: a thread that sleeps
    // while the clock runs on would come back arbitrarily far behind it and hold a processor until
    // the gap closed. A slice is what any thread gets in its turn, so a slice is the most that
    // sleeping can be worth.
    auto behind = std::min(Fair[level].virtualTime, thread.slice_);
    thread.virtualRuntime_ = std::max(thread.virtualRuntime_, Fair[level].virtualTime - behind);
  } else {
    // A level it has no history at, so there is no lag to carry and nothing owed either way.
    thread.virtualRuntime_ = Fair[level].virtualTime;
  }

  thread.fairLevel_ = level;
  thread.competing_ = true;
  ++Fair[level].competitors;

  thread.virtualDeadline_ = thread.virtualRuntime_ + thread.slice_;
}

// And a thread giving up on one, which is blocking or dying. Its virtual runtime stays where it is,
// to be carried to whatever it joins next.
//
// The scheduler lock must be held.
void Thread::leaveFair(Thread &thread) {
  if (!thread.competing_) {
    return;
  }

  thread.competing_ = false;
  assert(Fair[thread.fairLevel_].competitors);
  --Fair[thread.fairLevel_].competitors;
}

// Charges a thread for the processor time it has just had, and moves its level's clock on by that
// time divided between the threads sharing it.
//
// The scheduler lock must be held.
void Thread::chargeFair(Thread &thread, uint64_t elapsed) {
  if (!thread.competing_) {
    return;
  }

  auto &level = Fair[thread.fairLevel_];
  thread.virtualRuntime_ += elapsed;

  // The running thread is one of the competitors, so there is always at least one.
  assert(level.competitors);
  level.undivided += elapsed;
  level.virtualTime += level.undivided / level.competitors;
  level.undivided %= level.competitors;
}

// Slice expiry, deferred out of the timer interrupt as internal/kernel.h describes.
void sliceExpired(void *context) { Thread::schedule(); }

void reschedule() { currentPcb()->sliceExpiredDpc.queue(); }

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
      process_(process), threadPointer_(nullptr), timer_(Timer::create()), userStackTop_(stackTop),
      state_(State::kCreating), terminate_(false), slice_(kNormalSlice),
      latency_(Latency::kNormal) {
  kernelStackBase_ =
      reinterpret_cast<uintptr_t *>(reserveMapping(size_t{kMKernelStackPages + 1} * kPageSize));

  commitPages(addPtr(kernelStackBase_, kPageSize), size_t{kMKernelStackPages} * kPageSize,
              MemoryPermissions::kReadWrite);

  kernelStackPointer_ = addPtr(kernelStackBase_, size_t{kMKernelStackPages + 1} * kPageSize - 8);
  prepareKernelStack();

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

    // Joined before it is queued, because queueing is what makes it selectable and selection reads
    // the deadline this sets.
    joinFair(*this, priority);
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

Thread::Latency Thread::getLatency() { return latency_; }

void Thread::setLatency(Latency latency) {
  Spinlock::Region lock(SchedulerLock);

  latency_ = latency;
  slice_ = sliceOf(latency);

  // The deadline in force belongs to the slice already running and is left alone. Moving it here
  // would let a thread ask for a shorter slice over and over, each time pulling its deadline in
  // front of everything else, and be selected for as long as it kept asking.
}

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

  // The highest level with anything in it, and within that level whichever thread the fair
  // scheduler says is next. Strict priority between the levels, fairness inside one.
  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = pickFair(i);
    RunQueue[i]->erase(ThreadQueue::s_iterator_to(*selected));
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
      chargeFair(*current, elapsed);
    }
  }

  // The incoming thread's slice. A thread picked up with its slice already spent is starting a new
  // one, which is where the deadline moves; a thread preempted part way through keeps the deadline
  // it had, so the rest of its slice is still owed to it and it is still ahead of threads whose
  // slices start later.
  //
  // The idle thread competes for nothing and has no deadline to renew.
  if (selected->competing_ && (selected->virtualRuntime_ >= selected->virtualDeadline_)) {
    selected->virtualDeadline_ = selected->virtualRuntime_ + selected->slice_;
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
  uint64_t remainingSlice = 0;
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
        enqueue(*previous, levelOf(*previous));
      }
      break;

    case State::kWaitAborted:
    case State::kWaitProcessing:
      // Threads that are processing or aborting a wait may be preempted and rescheduled, but their
      // state belongs to the wait and must not change.
      enqueue(*previous, levelOf(*previous));
      break;

    case State::kWaitCommitted: {
      // Publish stack ownership atomically with respect to a signal aborting the commit.
      // Before Waiting the switch owns enqueueing; afterwards the waker owns it.
      uint32_t expected = State::kWaitCommitted;
      if (!previous->state_.compare_exchange_strong(expected, State::kWaiting)) {
        assert(expected == State::kWaitAborted);
        enqueue(*previous, levelOf(*previous));
      } else {
        // Blocked, so it is no longer dividing a processor with anything.
        leaveFair(*previous);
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
      leaveFair(*previous);
      reapable = previous;
      break;

    default:
      assert(false);
    }

    // If anything is waiting that could take this processor back, ask for a timer so that the
    // incoming thread is preempted when its slice is up rather than holding on until something else
    // happens to become ready. Asked after the outgoing thread is back on its queue, which is what
    // makes a switch between two threads of the same level count.
    auto *incoming = currentPcb()->currentThread;
    timerNeeded = preemptionPending(levelOf(*incoming));

    // What is left of the incoming thread's slice, which selectThread has already renewed if the
    // last one was spent. The idle thread has no slice; a processor that picked it up with work
    // queued is sent back through the scheduler below instead of being timed.
    if (incoming->competing_) {
      remainingSlice = incoming->virtualDeadline_ - incoming->virtualRuntime_;
    }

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
  if (timerNeeded && remainingSlice) {
    requestPreemption(getMonotonicTicks() + remainingSlice);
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
