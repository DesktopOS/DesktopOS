/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <arch/context.h>
#include <base/system/system.h>
#include <bit>
#include <cstdio>
#include <cstring>
#include <kernel/energy.h>
#include <kernel/layout.h>
#include <kernel/sampling.h>
#include <kernel/trace.h>
#include <utility>

namespace desktop::kernel {

// Time slice for each latency class, in microseconds. The measured wake path is about 8 us (see
// kernel/scheduling.md), so even the shortest slice is two orders of magnitude above the cost of a
// switch.
constexpr uint_fast64_t kInteractiveSlice = 1000;
constexpr uint_fast64_t kNormalSlice = 3000;
constexpr uint_fast64_t kBackgroundSlice = 9000;

// The level programs run at unless something lowers or raises them.
constexpr int kNormalLevel = static_cast<int>(Process::Priority::kNormal);

// How long a user thread below the normal level is queued without running before it is given one
// normal slice there, and the least time from one such slice to the next, whichever threads they
// go to. The first is what a thread waiting for a lock such a thread holds can lose; the second
// keeps any number of lowered threads to 3 ms in every 20, 15% of one processor.
constexpr uint64_t kStarvingAfter = 100000;
constexpr uint64_t kRescueSpacing = 20000;

// How many owners a waiting thread's level is passed along, each waiting for a lock the next holds.
// Bounds the time the scheduler lock is held; a longer chain leaves the threads past it as they
// were.
constexpr int kLongestChain = 16;

ThreadQueue *RunQueue[kMaxPriority + 1];
static Spinlock SchedulerLock{"scheduler"};

// Per-priority-level fairness state.
//
// Levels are still strictly prioritized: a non-empty level is always served before any level below
// it, and the kernel's own threads rely on that. The reaper runs above anything that can create
// work for it, so memory is returned before the freeing thread runs again, and the reclaim sweep
// runs below all request-driven work so it cannot slow the faults it is trying to help. Within a
// level, threads share the processor fairly (EEVDF); see kernel/scheduling.md.
struct FairLevel {
  // The level's virtual clock. It advances by the service delivered divided by the number of
  // competing threads, so a thread that has had exactly its fair share has a virtual runtime equal
  // to this.
  uint64_t virtualTime;

  // Remainder of service too small to divide among the competitors. Carrying it keeps the clock
  // from drifting behind by up to a microsecond per switch, which would eventually leave no thread
  // eligible.
  uint64_t undivided;

  // Number of ready or running threads at this level.
  uint_fast32_t competitors;
};

static FairLevel Fair[kMaxPriority + 1];

// When the next starving thread may be given a slice, in monotonic microseconds. Under the
// scheduler lock.
static uint64_t NextRescue = 0;

// How many threads are raised to the normal level for such a slice. Under the scheduler lock.
static uint_fast32_t Rescued = 0;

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

// Whether a thread has had no more than its share of its level: its virtual runtime has not passed
// the level's virtual time.
//
// The scheduler lock must be held.
bool Thread::eligible(const Thread &thread) {
  return thread.virtualRuntime_ <= Fair[thread.fairLevel_].virtualTime;
}

// Picks the next thread to run at a level: the eligible thread with the earliest deadline.
//
// If no thread is eligible, the earliest deadline is taken anyway. Virtual time is approximate
// because of the division, and a clock that has drifted slightly behind every thread would
// otherwise leave the processor idle with work queued.
//
// This is a linear scan. The design calls for an augmented tree with O(log n) selection, which is
// worth it with hundreds of runnable threads; with the single-digit counts seen here the scan is
// faster and simpler. Switch to the tree if levels start routinely holding more than a handful.
//
// The scheduler lock must be held.
Thread *Thread::pickFair(int level) {
  Thread *best = nullptr;
  bool bestEligible = false;

  for (auto &thread : *RunQueue[level]) {
    auto owed = eligible(thread);

    // Eligible threads beat ineligible ones; otherwise the earlier deadline wins.
    if (!best || (owed && !bestEligible) ||
        ((owed == bestEligible) && (thread.virtualDeadline_ < best->virtualDeadline_))) {
      best = &thread;
      bestEligible = owed;
    }
  }

  return best;
}

// Time the thread running on a processor has had since it was switched in.
static uint_fast64_t quantumOf(ProcessorControlBlock *pcb) {
  auto start = pcb->quantumStart.load();
  auto now = getMonotonicTicks();
  return (now > start) ? (now - start) : 0;
}

// The run queue a thread is on. While a thread is competing this is the level it joined, not its
// current priority: moving it to a queue it is not counted against would make the level's
// competitor count wrong.
//
// The scheduler lock must be held.
int Thread::levelOf(Thread &thread) {
  return thread.competing_ ? thread.fairLevel_ : static_cast<int>(thread.getAbsolutePriority());
}

// Whether anything queued could preempt a thread at this level. Only threads at or above the level
// can: schedule() preempts the lowest level running anywhere and compares slices only within the
// same level.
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

// Whether a processor is running its idle thread. A processor that has not made its first switch
// has neither thread set; comparing the two nulls would report it idle and send it an interrupt it
// cannot take yet.
static bool isIdle(ProcessorControlBlock *pcb) {
  return pcb->currentThread && (pcb->currentThread == pcb->idleThread.get());
}

// The processors in `mask` running their idle threads, one bit each.
//
// The scheduler lock must be held.
static uint64_t idleProcessorsIn(uint64_t mask) {
  uint64_t idle = 0;
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if ((mask & (uint64_t{1} << i)) && isIdle(pcb(static_cast<int>(i)))) {
      idle |= uint64_t{1} << i;
    }
  }
  return idle;
}

Placement Thread::placementAt(const PlacementTopology &topology, uint64_t now,
                              uint64_t runningSince, uint32_t share) {
  if (latency_ == Latency::kInteractive) {
    return Placement::kBig;
  }

  if ((latency_ == Latency::kBackground) || (levelOf(*this) < kNormalLevel)) {
    return Placement::kLittle;
  }

  // Its utilization up to now: the time since it last stopped running decays it, and a quantum it
  // is in the middle of adds to it.
  auto stopped = runningSince ? std::min(runningSince, now) : now;
  auto idle = (stopped > utilizationAt_) ? (stopped - utilizationAt_) : 0;
  auto running = now - stopped;
  auto utilization = accumulateUtilization(utilization_, idle, running, share);
  // Kept up to date whether or not busy threads move, so a change of preference takes effect at
  // the next placement.
  busy_ = busyUtilization(topology, busy_, utilization);
  return (busy_ && placementMovesBusy()) ? Placement::kBig : Placement::kNormal;
}

Thread *Thread::pickPlaced(const PlacementTopology &topology, int level, Placement wanted,
                           unsigned self, uint64_t now) {
  // A thread suits this processor unless it prefers the other kind and a processor of that kind is
  // idle, which schedule() has woken or will wake for it.
  auto big = (topology.big & (uint64_t{1} << self)) != 0;
  auto otherIdle = idleProcessorsIn(big ? topology.little : topology.big) != 0;

  Thread *best = nullptr;
  Thread *bestWanted = nullptr;
  bool bestEligible = false;
  for (auto &thread : *RunQueue[level]) {
    auto placement = thread.placementAt(topology, now, 0, 0);
    auto prefersBig = placement == Placement::kBig;
    if (otherIdle && (prefersBig != big)) {
      continue;
    }

    // As pickFair chooses, among the threads that suit, and separately the eligible thread placed
    // as this processor was woken for with the earliest deadline.
    auto owed = eligible(thread);
    if (!best || (owed && !bestEligible) ||
        ((owed == bestEligible) && (thread.virtualDeadline_ < best->virtualDeadline_))) {
      best = &thread;
      bestEligible = owed;
    }
    if (owed && (placement == wanted) &&
        (!bestWanted || (thread.virtualDeadline_ < bestWanted->virtualDeadline_))) {
      bestWanted = &thread;
    }
  }

  return bestWanted ? bestWanted : best;
}

void Thread::chargeUtilization(Thread &thread, uint64_t start, uint64_t now, uint32_t share) {
  auto idle = (start > thread.utilizationAt_) ? (start - thread.utilizationAt_) : 0;
  thread.utilization_ = accumulateUtilization(thread.utilization_, idle, now - start, share);
  thread.utilizationAt_ = now;
}

void Thread::schedule() {
  int lowestPriority = INT_MAX;
  size_t queued = 0;
  int selected = -1;

  // No thread is running on this processor yet, which only happens while it is being started. Its
  // starter calls schedule() once the run queue is built; kicking the processor from here would
  // switch to the first queued thread before the rest are queued.
  if (!currentPcb()->currentThread) {
    return;
  }

  Spinlock::Region lock(SchedulerLock);

  // First, since they move threads to other levels.
  endSpentRescues();
  rescueStarving();

  // A thread about to block gives this processor up within microseconds, and the switch takes the
  // best thread queued. That thread needs no other processor, so everything below is decided for
  // the rest of the queue.
  size_t handedOver = currentPcb()->currentThread->handingOff_.load(std::memory_order_relaxed);
  auto handingOver = handedOver;

  // The highest priority with a thread to place. A lower queue is never a reason to interrupt a
  // thread.
  int waiting = -1;
  int top = -1;
  for (auto priority = kMaxPriority; priority >= 0; --priority) {
    auto here = RunQueue[priority]->size();
    queued += here;

    if ((top == -1) && here) {
      top = priority;
    }
    if ((waiting == -1) && (here > handingOver)) {
      waiting = priority;
    }
    handingOver -= std::min(here, handingOver);
  }

  if (waiting == -1) {
    return;
  }

  queued -= handedOver;

  // Kick idle processors first, ignoring the quantum. Interrupting an idle thread costs nothing,
  // and waiting would leave a processor halted while work is queued. It also avoids interrupting a
  // busy processor while another is halted.
  //
  // Kick one per queued thread, not just the first idle processor found. This one first when it is
  // idle, as when a timer it expired or an interrupt it took woke the thread: it is awake already,
  // and any other would have to be woken.
  uint_fast64_t idleProcessors = 0;
  auto self = currentPcb()->number;
  if (auto *topology = placementTopology()) {
    // On a hybrid machine each thread wakes the idle processor its placement prefers, and a thread
    // placed on little processors leaves the big ones asleep. The thread a handoff will give this
    // processor needs none.
    auto idle = idleProcessorsIn(~uint64_t{0});
    auto *kept = (handedOver && (top >= 0)) ? pickFair(top) : nullptr;
    auto now = getMonotonicTicks();
    for (auto priority = kMaxPriority; (priority >= 0) && idle; --priority) {
      for (auto &thread : *RunQueue[priority]) {
        if (&thread == kept) {
          continue;
        }

        auto wanted = thread.placementAt(*topology, now, 0, 0);
        auto chosen = choosePlacement(*topology, idle, self, wanted);
        if (chosen < 0) {
          continue;
        }

        idle &= ~(uint64_t{1} << chosen);
        idleProcessors |= uint_fast64_t{1} << chosen;
        pcb(chosen)->placement.wokenFor = wanted;
        if (!idle) {
          break;
        }
      }
    }
  } else {
    size_t woken = 0;
    if (isIdle(currentPcb())) {
      idleProcessors |= uint_fast64_t{1} << self;
      ++woken;
    }

    for (uint_fast32_t i = 0; (i < processorCount()) && (woken < queued); ++i) {
      if ((i != self) && isIdle(pcb(i))) {
        idleProcessors |= uint_fast64_t{1} << i;
        ++woken;
      }
    }
  }

  if (idleProcessors) {
    if (static_cast<size_t>(std::popcount(idleProcessors)) < queued) {
      armRescue();
    }
    lock.release();

    for (; idleProcessors; idleProcessors &= idleProcessors - 1) {
      invokeScheduler(__builtin_ctzl(idleProcessors));
    }

    return;
  }

  armRescue();

  // Find the lowest level running on any processor. Processors are counted from allocation, before
  // they are started, so skip any that have not made their first switch. An idle processor is left
  // here only on a hybrid machine, where it is a big one placement chose not to wake.
  //
  // By the level each thread is counted against, which is the queue completeSwitch returns it to,
  // rather than its priority, which a concurrent change may have moved ahead of that level.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    if (!pcb(i)->currentThread || isIdle(pcb(i))) {
      continue;
    }

    lowestPriority = std::min(levelOf(*pcb(i)->currentThread), lowestPriority);
  }

  // If all processors are running higher priority threads, there is nothing left to do.
  if (lowestPriority > waiting) {
    return;
  }

  // Among processors running that priority, choose the victim: a thread that has used up its slice
  // before one that has not, and among those, whichever has received the most service.
  //
  // Ranking by deadline instead would not work. A thread that has overrun keeps the deadline set
  // when its slice began, which is early, so the thread most recently given a slice would be picked
  // while a thread that never yields keeps its processor indefinitely.
  //
  // A processor already asked and yet to switch is passed over. Each slice has one timer, which
  // the switch it leads to replaces, so where two slices end together and both choose the same
  // processor, the second timer is lost, and the threads that remain run past their slices.
  bool victimSpent = false;
  uint64_t victimService = 0;
  uint64_t victimDeadline = 0;
  uint64_t victimRemaining = 0;
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    auto *running = pcb(i)->currentThread;
    if (!running || isIdle(pcb(i)) || pcb(i)->switchAsked ||
        (levelOf(*running) != lowestPriority)) {
      continue;
    }

    // Add the time since it was switched in. Virtual runtime is only updated when a thread is
    // switched off, so without this a running thread never appears to have used its slice and is
    // never preempted.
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

  // Decide whether the best waiting thread should take the victim's processor.
  //
  // If it is at a higher level, it preempts immediately. At the same level, the thread with the
  // earlier deadline wins: an eligible waiting thread whose slice ends sooner preempts, otherwise
  // the running thread keeps the processor until its slice ends. This lets threads with short
  // slices be served promptly without interrupting threads with long ones needlessly.
  //
  // A victim that has used up its slice is always preempted. Otherwise a thread with a long slice,
  // whose deadline is far off by construction, could be kept waiting indefinitely behind threads
  // that keep renewing nearer deadlines.
  if ((waiting == lowestPriority) && !victimSpent) {
    auto *candidate = pickFair(waiting);

    if (!candidate || (candidate->virtualDeadline_ >= victimDeadline)) {
      // Not worth preempting yet, so ask to be called again when the victim's slice ends. The
      // victim may have no timer: completeSwitch only arms one if something was already queued, so
      // dropping the request here could leave the queued threads waiting forever.
      //
      // The timer is armed on this processor, since a comparator belongs to the processor that owns
      // it and the decision is made here.
      requestPreemption(getMonotonicTicks() + victimRemaining);
      return;
    }
  }

  pcb(selected)->switchAsked = true;
  lock.release();
  invokeScheduler(selected);
}

// Adds a thread to a run queue. All enqueuing goes through here.
//
// The queue links are stored in the thread, so enqueuing a thread that is already queued corrupts
// the first queue and leaves the thread on neither. The symptom is a ready thread that never runs,
// far from the cause, so check and panic here.
//
// The scheduler lock must be held.
static void enqueue(Thread &thread, uint_fast8_t priority) {
  if (thread.ThreadQueueHook::is_linked()) {
    char message[96];
    snprintf(message, sizeof(message), "Thread %llu was queued while already queued",
             static_cast<unsigned long long>(thread.getId()));
    panic(message);
  }

  thread.queued(getMonotonicTicks());
  RunQueue[priority]->push_back(thread);
}

// Adds a thread to its level's fair share accounting. Called whenever a thread becomes ready
// without already competing: when it starts and when it wakes from a wait.
//
// A thread's virtual runtime can be carried forward but never moved back, so sleeping earns no
// credit. A thread that is behind (owed time it did not use) loses most of that lag here; otherwise
// a thread could sleep in a loop to build up an arbitrary claim on the processor. A thread that is
// ahead keeps its debt, so the same loop cannot clear it.
//
// Low latency comes from a short slice, which puts the deadline near, not from accumulated credit.
//
// The scheduler lock must be held.
void Thread::joinFair(Thread &thread, int level) {
  assert(!thread.competing_);

  // Virtual runtime is only meaningful against the clock it was measured on. Each level's clock
  // runs at a rate set by its competitor count, so a thread arriving from a faster level would look
  // far ahead of its share and could starve until this level's clock caught up.
  if (thread.fairLevel_ == level) {
    // Returning to the same level: keep its position, but at most one slice behind the clock, and
    // keep any debt.
    //
    // Allowing up to one slice of lag is what lets a waking thread preempt. The running thread was
    // eligible when chosen, so its deadline is at most a slice past the clock; a waking thread
    // placed exactly at the clock could never have an earlier deadline. Without the lag, nothing
    // woken would preempt, and on one processor every reply would wait for the sender's slice to
    // end.
    //
    // The lag is bounded to one slice so that sleeping cannot build an arbitrarily large claim.
    auto behind = std::min(Fair[level].virtualTime, thread.currentSlice());
    thread.virtualRuntime_ = std::max(thread.virtualRuntime_, Fair[level].virtualTime - behind);
  } else {
    // New level with no history: start at the clock.
    thread.virtualRuntime_ = Fair[level].virtualTime;
  }

  thread.fairLevel_ = level;
  thread.competing_ = true;
  ++Fair[level].competitors;

  thread.virtualDeadline_ = thread.virtualRuntime_ + thread.currentSlice();
}

// Removes a thread from fair share accounting when it blocks or exits. Its virtual runtime is kept
// for the next level it joins.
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

// Charges a thread for processor time it has just used, and advances its level's clock by that time
// divided among the competitors.
//
// The scheduler lock must be held.
void Thread::chargeFair(Thread &thread, uint64_t elapsed) {
  if (!thread.competing_) {
    return;
  }

  auto &level = Fair[thread.fairLevel_];
  thread.virtualRuntime_ += elapsed;

  // The running thread is a competitor, so the count is nonzero.
  assert(level.competitors);
  level.undivided += elapsed;
  level.virtualTime += level.undivided / level.competitors;
  level.undivided %= level.competitors;
}

// Deferred from the timer interrupt; see internal/kernel.h.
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

Thread::Thread(uint64_t id, Process *process, ThreadFunction address, void *context,
               void *entryPoint, void *stackTop)
    : Object(Wait::kSignalled, kSignalReady | kSignalSuspended, 0, 0, id), context_(context),
      entryPoint_(entryPoint), function_(address), parking_(Semaphore::create(0, INT_MAX)),
      kernelStackBase_(nullptr), kernelStackPointer_(nullptr), priority_(Priority::kNormal),
      process_(process), threadPointer_(nullptr), timer_(Timer::create()), userStackTop_(stackTop),
      state_(State::kCreating), terminate_(false), resume_(Semaphore::create(0, INT_MAX)),
      slice_(kNormalSlice), latency_(Latency::kNormal) {
  kernelStackBase_ =
      reinterpret_cast<uintptr_t *>(reserveMapping(size_t{kMKernelStackPages + 1} * kPageSize));

  commitPages(addPtr(kernelStackBase_, kPageSize), size_t{kMKernelStackPages} * kPageSize,
              MemoryPermissions::kReadWrite, KernelUse::kStacks);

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
  // The reaper has taken a thread that ran, or was asked to end, off its process's list. One never
  // started is still there when its last handle closes. If it was the last, the process ends here,
  // as it does in the reaper: the calling thread is not one of its own, which are all listed.
  if (process_->removeThread(this)) {
    process_->teardown();
  }

  // processWaitBlocks removes every wait block on the way through terminateSelf. One left here
  // would still be linked into another object's waiter list.
  assert(awaiting_.empty());

  // A thread freed while on a run queue leaves the queue pointing at freed memory.
  if (ThreadQueueHook::is_linked()) {
    char message[96];
    snprintf(message, sizeof(message), "Thread %llu was destroyed while on a run queue",
             static_cast<unsigned long long>(getId()));
    panic(message);
  }

  if (kernelStackPointer_) {
    decommitPages(addPtr(kernelStackBase_, kPageSize), size_t{kMKernelStackPages} * kPageSize,
                  KernelUse::kStacks);
  }

  if (kernelStackBase_) {
    freeReservation(kernelStackBase_);
  }

  if (exceptionGlobals_) {
    freeExceptionGlobals(exceptionGlobals_);
  }
}

void **currentExceptionGlobals() {
  auto *thread = currentThread();
  return thread ? &thread->exceptionGlobals_ : nullptr;
}

Semaphore &Thread::parking() { return *parking_; }

void Thread::noteWake(ObjectType signalled) {
  if (!traceEnabled(TraceCategory::kSched)) {
    return;
  }

  // At dispatch level or above, so the control block read is this processor's throughout.
  auto irql = getIrql();
  auto previous = (irql < Irql::kDispatch) ? InterruptProtection::raise(Irql::kDispatch) : irql;

  const auto *source = currentPcb()->servicing;
  auto *waker = currentThread();
  waker_ = (source || !waker) ? 0 : waker->getId();
  wakeSource_ = reinterpret_cast<uintptr_t>(source);
  wokenSignalled_ = static_cast<uint32_t>(signalled);
  wokenAt_ = getMonotonicTicks();

  if (irql < Irql::kDispatch) {
    InterruptProtection::lower(previous);
  }
}

Thread::Handoff::Handoff() : thread_(currentThread()) {
  thread_->handingOff_.store(true, std::memory_order_relaxed);
}

Thread::Handoff::~Handoff() {
  if (thread_->handingOff_.exchange(false, std::memory_order_relaxed)) {
    schedule();
  }
}

void Thread::addToRunQueue() {
  state_ = State::kReady;

  {
    Spinlock::Region lock(SchedulerLock);

    // The level is read under the lock that priority changes take. Read before it, a change landing
    // in between would find the thread not yet competing and leave it to join the old level.
    auto priority = getAbsolutePriority();

    // Join before enqueuing: enqueuing makes the thread selectable, and selection reads the
    // deadline that joinFair sets.
    joinFair(*this, priority);
    enqueue(*this, priority);
  }

  schedule();
}

ThreadRef Thread::create(ThreadFunction address, void *context) {
  if (!address) {
    throw InvalidParameterException();
  }

  auto thread = (new Thread(allocateId(), currentProcess(), address, context, nullptr, nullptr))
                    ->makeShared<Thread>();

  // Registered with the process here rather than in the constructor. If the process is already
  // ending it refuses the thread, and the throw then destroys a fully constructed object and frees
  // its kernel stack; a throw from the constructor would leak it.
  thread->process_->addThread(thread.get());
  return thread;
}

ThreadRef Thread::create(const ProcessRef &process, void *entryPoint, void *stackTop,
                         void *argument) {
  if (!process || process->isSystem() || !entryPoint || !stackTop) {
    throw InvalidParameterException();
  }

  // Both are loaded by the iretq into ring three. A non-canonical address would fault before the
  // privilege change, with a kernel code segment, which looks like a kernel bug.
  if (!isUserRange(entryPoint, 1) || !isUserRange(stackTop, 1)) {
    throw InvalidParameterException();
  }

  auto thread = (new Thread(allocateId(), process.get(), nullptr, argument, entryPoint, stackTop))
                    ->makeShared<Thread>();

  thread->process_->addThread(thread.get());
  return thread;
}

ThreadRef Thread::current() { return currentThread()->makeShared<Thread>(); }

uint_fast8_t Thread::getAbsolutePriority() {
  return std::max(ownLevel(), static_cast<uint_fast8_t>(boost_.load(std::memory_order_relaxed)));
}

uint_fast8_t Thread::ownLevel() {
  auto priority = static_cast<int_fast8_t>(process_->getPriority()) +
                  static_cast<int_fast8_t>(priority_.load(std::memory_order_relaxed));

  priority = std::max(priority, 0);
  priority = std::min(priority, 8);
  return priority;
}

void Thread::fillInfo(ObjectInfo &info) {
  info.thread.processId = process_->getId();
  copyName(info.thread.name);

  // The calling thread is running, so its current quantum is added; any other thread's is not.
  if (this == currentThread()) {
    uint64_t process = 0;
    runningTotals(info.thread.processorMicroseconds, process);
  } else {
    info.thread.processorMicroseconds = getProcessorMicroseconds();
  }
}

void Thread::setName(const char *name, size_t length) {
  if (length >= sizeof(name_)) {
    length = sizeof(name_) - 1;
  }

  Spinlock::Region lock(nameLock_);
  for (size_t i = 0; i < length; ++i) {
    auto byte = static_cast<unsigned char>(name[i]);
    name_[i] = ((byte < 0x20) || (byte == 0x7f)) ? '?' : name[i];
  }
  name_[length] = '\0';
}

void Thread::copyName(char *into) {
  Spinlock::Region lock(nameLock_);
  memcpy(into, name_, sizeof(name_));
}

void Thread::copyNameUnlocked(char *into) const {
  memcpy(into, name_, sizeof(name_));
  into[sizeof(name_) - 1] = '\0';
}

// The fixed top of the kernel stack, where traps from user mode land. Unlike kernelStackPointer_,
// this does not move.
void *Thread::kernelStackTop() const {
  return addPtr(kernelStackBase_, size_t{kMKernelStackPages + 1} * kPageSize);
}

Thread::Priority Thread::getPriority() { return priority_.load(std::memory_order_relaxed); }

Thread::Latency Thread::getLatency() { return latency_; }

void Thread::yield() {
  auto *self = currentThread();

  {
    Spinlock::Region lock(SchedulerLock);
    if (!self->competing_ || !preemptionPending(levelOf(*self))) {
      return;
    }

    // As if the slice had run out, which is what makes a yield more than a reschedule: selection
    // at this level then prefers every thread whose deadline is earlier, while the virtual runtime,
    // and so the share this thread is owed, is unchanged.
    self->virtualDeadline_ += self->currentSlice();
  }

  // The scheduler takes a queued thread over the running one, so it switches; this thread is
  // queued again and resumes when its turn comes. If the thread has moved to another processor
  // since the check, that processor reschedules instead, which a hint can afford.
  invokeScheduler(-1);
}

void Thread::setLatency(Latency latency) {
  Spinlock::Region lock(SchedulerLock);

  latency_ = latency;
  slice_ = sliceOf(latency);

  // The current deadline belongs to the slice already running and is not changed. Otherwise a
  // thread could repeatedly request a shorter slice to keep pulling its deadline ahead of
  // everything else.
}

void Thread::charge(uint64_t microseconds, uint64_t now) {
  processorMicroseconds_.fetch_add(microseconds, std::memory_order_relaxed);
  process_->processorMicroseconds_.fetch_add(microseconds, std::memory_order_relaxed);

  // The process's teardown waits for this thread to stop running anywhere, so its address space is
  // still there.
  if (auto *space = process_->addressSpace_.get()) {
    space->ran(now);
  }
}

void Thread::runningTotals(uint64_t &thread, uint64_t &process) {
  InterruptProtection::Region region(Irql::kDispatch);
  auto *self = currentThread();
  auto running = quantumOf(currentPcb());
  thread = self->getProcessorMicroseconds() + running;
  process = self->process_->getProcessorMicroseconds() + running;
}

ProcessRef Thread::getProcess() { return process_; }

Thread::State Thread::getState() { return static_cast<State>(state_.load()); }

void Thread::setThreadPointer(void *address) {
  threadPointer_ = address;

  // Apply it now as well: the calling thread is the one running, and it returns to ring three from
  // the system call without passing through the scheduler.
  if (this == currentThread()) {
    writeThreadPointer(address);
  }
}

int Thread::processWaitBlocks(bool abandonAll) {
  // Notifications from every object, delivered at the end. Returning a count can wake a watcher of
  // that object, which must not happen while holding the object lock taken below.
  Object::Notifications pending;

  // Remove every block from its object first. Removal settles whether a block was signalled, since
  // no signaller can reach it afterwards; only then can the first signalled block be found and the
  // other counts returned.
  for (const auto &block : awaiting_) {
    auto object = block->object;
    Spinlock::Region lock(object->lock_);

    if (block->WaiterHook::is_linked()) {
      object->waiters_.erase(Waiters::s_iterator_to(*block));

      // Still queued, so never signalled and never acquired: its count goes back now, under the
      // lock that removed it. A negative count stands for that many queued blocks, so returning it
      // later would leave a window where a signal sees the count as owed to a waiter that is gone,
      // wakes nobody, and reports nothing to watchers; the count it then raised would report never.
      //
      // The count stays at or below zero, since this block was one of those it stood for, so
      // kSignalReady does not change.
      if (object->wait_ == Object::Wait::kCounting) {
        ++object->count_;
      }
    }
  }

  // The first signalled block is the object this wait acquired. There is none when abandonAll is
  // set: either an object was already signalled before any blocks were registered and its count was
  // taken there, or nothing was acquired.
  const WaitBlock *acquired = nullptr;
  if (!abandonAll) {
    for (const auto &block : awaiting_) {
      if (block->signalled) {
        acquired = block.get();
        break;
      }
    }
  }

  // Every other signalled block is abandoned too, before or after the acquired one, and all of them
  // if the wait timed out or was abandoned. A signaller gave each a count that must be returned or
  // the next waiter will block on a count that is never delivered. Unsignalled blocks returned
  // theirs above.
  for (const auto &block : awaiting_) {
    auto object = block->object;
    if ((block.get() == acquired) || !block->signalled ||
        (object->wait_ != Object::Wait::kCounting)) {
      continue;
    }

    // Through the signal path, which may wake another waiter or report to watchers. Locked, since
    // signalLocked does not take the lock itself.
    Spinlock::Region lock(object->lock_);
    object->signalLocked(1, INT_MAX, pending);
  }

  // The timer's block has number -1, so a wait satisfied only by its deadline reports a timeout,
  // like a wait that acquired nothing.
  int ret = acquired ? acquired->number : -1;
  awaiting_.clear();

  // Every wait ends here, so cancel the timeout here. Otherwise a wait satisfied before its
  // deadline would leave the timer armed into the next wait.
  timer_->cancel();

  // The state may have been WaitAborted.
  state_ = State::kRunning;

  // Delivered with no object lock held.
  pending.flush();
  return ret;
}

void Thread::selectThread() {
  Thread *current = currentPcb()->currentThread;
  Thread *selected = nullptr;
  auto &placement = currentPcb()->placement;
  auto self = currentPcb()->number;

  Spinlock::Region lock(SchedulerLock);
  currentPcb()->switchAsked = false;

  // Read before selecting, for placement, and used below for the quanta.
  auto now = getMonotonicTicks();

  // On a hybrid machine: what schedule() woke this processor for, which it takes ahead of others at
  // the same level, and whether a look at the thread it runs finds it belongs on the other kind
  // while one of that kind is idle, which gives the thread up to be placed again: on a little
  // processor, a thread that keeps it busy; on a big one, a thread that never moves to one, which
  // an awake big processor took while no little one was idle.
  auto *topology = placementTopology();
  auto onBig = topology && (topology->big & (uint64_t{1} << self));
  auto wokenFor = std::exchange(placement.wokenFor, Placement::kNone);
  auto look = placement.lookNow.load(std::memory_order_relaxed);
  if (look) {
    placement.lookNow.store(false, std::memory_order_relaxed);
  }
  auto keeps = current && (current->state_ == State::kRunning);
  auto running = keeps && (current != currentPcb()->idleThread.get());
  auto moving = false;
  if (topology && look && running) {
    auto wanted = current->placementAt(*topology, now, currentPcb()->quantumStart.load(),
                                       topology->share[self]);
    auto staysLittle =
        (wanted == Placement::kLittle) || ((wanted == Placement::kNormal) && !placementMovesBusy());
    moving = onBig ? (staysLittle && idleProcessorsIn(topology->little))
                   : ((wanted == Placement::kBig) && idleProcessorsIn(topology->big));
  }

  // The processor looks again, every kPlacementLook, at a thread that might come to belong on the
  // other kind. A little one at a thread placed normally, which might come to keep it busy, unless
  // busy threads stay where they are. A big one at a thread that never moves to one: a background
  // or below-normal thread, or, while busy threads stay where they are, any but an interactive one.
  auto planLook = [&](Thread *thread) {
    uint64_t at = 0;
    if (topology && thread && (thread->latency_ != Latency::kInteractive)) {
      auto normal = (thread->latency_ == Latency::kNormal) && (levelOf(*thread) >= kNormalLevel);
      auto moves = placementMovesBusy();
      if (onBig ? (!normal || !moves) : (normal && moves)) {
        at = now + kPlacementLook;
      }
    }

    auto previous = placement.lookAt.exchange(at, std::memory_order_relaxed);
    if (at) {
      requestPreemption(at);
    } else if (previous) {
      withdrawPreemption(previous);
    }
  };

  // Strict priority between levels, fair scheduling within the highest non-empty one. On a hybrid
  // machine, only among the threads there that suit this processor, leaving the rest to the idle
  // processors woken for them; but a thread handing off gives its processor to the best thread
  // queued, wherever that thread would be placed, as schedule() planned.
  auto handing = current && current->handingOff_.load(std::memory_order_relaxed);
  for (int i = kMaxPriority; i >= 0; --i) {
    if (RunQueue[i]->empty()) {
      continue;
    }

    selected = (topology && !handing) ? pickPlaced(*topology, i, wokenFor, self, now) : pickFair(i);
    if (selected) {
      RunQueue[i]->erase(ThreadQueue::s_iterator_to(*selected));
    }
    break;
  }

  if (!selected && keeps && !moving) {
    if (look) {
      planLook(running ? current : nullptr);
    }
    return;
  } else if (selected) {
    // A thread on a run queue in any other state means the scheduler lost track of it. Panic with
    // the state rather than asserting, since the state identifies which path went wrong.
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

  // Start the incoming thread's quantum and charge the outgoing thread for the one that ended.
  //
  // This is done here rather than in completeSwitch because this is the only point that has both
  // the start of the previous quantum and the current time; by completeSwitch the start has been
  // overwritten. The cost is an exchange instead of a store and two relaxed adds; the clock is read
  // anyway.
  auto start = currentPcb()->quantumStart.exchange(now);

  // A processor making its first switch has no previous quantum. Charging from zero would bill all
  // time since boot to the running thread.
  if (current && start && (now > start)) {
    auto elapsed = now - start;

    // The idle thread belongs to the system process, so charging it there would make an idle
    // machine look like the kernel was busy. Count it as processor idle time instead.
    if (current == currentPcb()->idleThread.get()) {
      currentPcb()->idleMicroseconds.fetch_add(elapsed, std::memory_order_relaxed);
    } else {
      current->charge(elapsed, now);
      chargeFair(*current, elapsed);
      if (topology) {
        chargeUtilization(*current, start, now, topology->share[self]);
      }
    }
  }

  // The thread given up goes back on the queue in completeSwitch, which then places it.
  placement.moving = moving;
  if (topology || placement.lookAt.load(std::memory_order_relaxed)) {
    planLook((selected == currentPcb()->idleThread.get()) ? nullptr : selected);
  }

  // The frequency governor judges by how long the processor was busy, which changes only here, and
  // runs an interactive thread at the fastest allowed state.
  auto wasIdle = !current || (current == currentPcb()->idleThread.get());
  auto toIdle = selected == currentPcb()->idleThread.get();
  auto interactive = !toIdle && (selected->latency_ == Latency::kInteractive);

  // An idle processor has no reason to wake for a starving thread that has since run. One can still
  // be queued on a hybrid machine, where a big processor leaves it to the little ones. Before the
  // calls below, which ask for deadlines of their own that this one may have covered.
  if (toIdle && currentPcb()->rescueAt.load(std::memory_order_relaxed) && !longestStarving()) {
    withdrawPreemption(currentPcb()->rescueAt.exchange(0, std::memory_order_relaxed));
  }

  if ((wasIdle != toIdle) || (interactive != currentPcb()->performance.interactive)) {
    performanceSwitch(toIdle, interactive, now);
  }

  // The energy counters are read where the processor starts or stops being busy, so a core's total
  // is current when it goes idle and its time idle is counted when it wakes.
  if (wasIdle != toIdle) {
    energySwitch(toIdle, now);
    lockupSwitch(toIdle, now);
  }

  // Sampling starts and stops there too, since only a busy processor is sampled, and takes a sample
  // the outgoing thread is owed at any switch. Before the current thread changes, while the
  // processor is still on the outgoing thread's stack.
  samplingSwitch(wasIdle, toIdle, now);

  // A thread whose slice is used up starts a new one, so its deadline moves. A thread preempted
  // partway through keeps its deadline and the remainder of its slice.
  //
  // The idle thread does not compete and has no deadline.
  if (selected->competing_ && (selected->virtualRuntime_ >= selected->virtualDeadline_)) {
    selected->virtualDeadline_ = selected->virtualRuntime_ + selected->currentSlice();
  }

  // Do not transition special states (such as wait) to running.
  if (selected->state_ == State::kReady) {
    selected->state_ = State::kRunning;
  }

  currentPcb()->currentThread = selected;

  // Published for readers of other processors' control blocks. kIdleProcessor is used rather than
  // the system process's ID so idle time is distinguishable from kernel threads running.
  auto incoming = (selected == currentPcb()->idleThread.get())
                      ? uint64_t{desktop::kIdleProcessor}
                      : uint64_t{selected->process()->getId()};
  currentPcb()->runningProcessId.store(incoming, std::memory_order_relaxed);

  // Record which thread this processor is switching to, and, for a thread starting after a wait,
  // who woke it and how long ago. Without this, a span waiting on another process and a span that
  // is computing look the same in a trace, and the wakes are what let the host follow a wait to
  // what ended it (library/trace.md#critical-paths).
  //
  // Uses the clock value read above, so the only cost is an append to this processor's buffer. The
  // wake is taken whether or not anything is traced, so one noted before tracing stopped is not
  // reported when it starts again.
  selected->chosen(now);
  auto wokenAt = std::exchange(selected->wokenAt_, 0);
  if (traceEnabled(TraceCategory::kSched)) {
    uint64_t values[4];
    size_t count = 0;
    if (wokenAt) {
      values[count++] = selected->waker_;
      values[count++] = (now > wokenAt) ? (now - wokenAt) : 0;
      values[count++] = selected->wokenSignalled_;
      // A kernel function, recorded as Kernel.dbg names it, as sampling's frames are.
      if (selected->wakeSource_) {
        values[count++] = kernelLinkAddress(selected->wakeSource_);
      }
    }

    traceRecord(TraceKind::kSwitch, TraceCategory::kSched, nullptr, selected->getId(), incoming,
                now, values, count);
  }

  // Let go of any guest the outgoing thread left loaded, so another processor can run it.
  unloadGuest(current);

  // Point the TSS at the incoming thread's kernel stack, so the next trap from user mode lands
  // there.
  setKernelStack(selected->kernelStackTop());

  // Restore the incoming thread's TLS register (FS base or TPIDR_EL0). It is not part of the trap
  // frame, so nothing else restores it; otherwise a user thread would see another thread's errno
  // and stack guard. Kernel threads do not use user TLS, so zero is correct for them.
  writeThreadPointer(selected->threadPointer_);

  // Load the incoming thread's address space. The upper half is shared and global, and the user
  // half's translations are tagged, so this processor keeps both address spaces'.
  auto process = selected->process_.get();
  if (process != currentPcb()->currentProcess) {
    currentPcb()->currentProcess = process;
    switchAddressSpace(process->addressSpace().tables());
  }

  // And its I/O port permissions. This is outside the check above because a processor can start
  // with its control block already naming the process it will run, in which case no change is
  // detected and the ports would stay closed. It costs two loads when neither process holds ports.
  setIoPortPermissions(process);

  // The outgoing thread is not touched here. This processor is still on its kernel stack (this
  // frame and the return into the scheduler stub are on it), so requeueing the thread now would let
  // another processor resume it on the same stack. completeSwitch handles it after the stub loads
  // the incoming stack pointer.
  currentPcb()->previousThread = current;

  lock.release();
}

void Thread::completeSwitch() {
  auto previous = currentPcb()->previousThread;
  currentPcb()->previousThread = nullptr;

  // Nothing was switched away from: the idle thread was reselected. Publishing it would change the
  // state it is running in.
  if (!previous || (previous == currentPcb()->currentThread)) {
    return;
  }

  bool idleWithWork = false;
  bool timerNeeded = false;
  uint64_t remainingSlice = 0;
  Thread *reapable = nullptr;

  {
    Spinlock::Region lock(SchedulerLock);

    // A rescued thread that has had its slice goes back to its own level. One preempted partway
    // through keeps its place at the normal level until it has.
    if (previous->rescued_ && (previous->virtualRuntime_ >= previous->virtualDeadline_)) {
      endRescue(*previous);
    }

    switch (previous->state_.load()) {
    case State::kRunning:
      // Preempted with work left, so requeue it.
      previous->state_ = State::kReady;

      // Except the idle thread, which belongs to one processor and is reached through its control
      // block. On a shared queue, another processor could run it on the same kernel stack.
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
        // Blocked, so it no longer competes, and what it blocked on is not starvation.
        leaveFair(*previous);
        endRescue(*previous);
      }
      break;
    }

    case State::kTerminating:
      endRescue(*previous);

      // Hand the thread to the reaper now that this processor is off its stack. Handing it over
      // earlier would make the reaper wait for the thread to finish running, which on one processor
      // deadlocks: the reaper's own higher priority keeps the thread from being scheduled.
      previous->state_.store(State::kTerminated, std::memory_order_release);
      leaveFair(*previous);
      reapable = previous;
      break;

    default:
      assert(false);
    }

    // If anything queued could preempt the incoming thread, arm a timer for the end of its slice.
    // This is checked after the outgoing thread is requeued, so a switch between two threads at the
    // same level counts.
    auto *incoming = currentPcb()->currentThread;
    timerNeeded = preemptionPending(levelOf(*incoming));

    // The outgoing thread may have been requeued below the one now running, which no slice timer
    // covers.
    armRescue();

    // The remainder of the incoming thread's slice (selectThread has already renewed it if it was
    // used up). The idle thread has no slice; if it was picked with work queued, the processor goes
    // back through the scheduler below instead.
    if (incoming->competing_) {
      remainingSlice = incoming->virtualDeadline_ - incoming->virtualRuntime_;
    }

    // The incoming thread was chosen before the outgoing one was requeued, so this processor may be
    // about to idle with work queued. Nothing else would notice.
    idleWithWork = timerNeeded && isIdle(currentPcb());
  }

  // Outside the scheduler lock: handing over a thread signals a semaphore that wakes the reaper,
  // which takes this lock to enqueue it.
  if (reapable) {
    reapThread(reapable);
  }

  // Armed on this processor's own comparator; no other processor is interrupted.
  if (timerNeeded && remainingSlice) {
    requestPreemption(getMonotonicTicks() + remainingSlice);
  }

  // Reschedule now instead of halting for a slice with a runnable thread queued, and place a thread
  // given up for a big processor.
  auto moved = std::exchange(currentPcb()->placement.moving, false);
  if (idleWithWork || moved) {
    schedule();
  }
}

// The queues are oldest first, so the first user thread on each is the one that joined it first. A
// thread moved between two of these levels keeps the time it was first queued but joins the back,
// and is found once those ahead of it have run.
//
// Only user threads: the reclaim sweep runs below them so that it cannot slow the faults it is
// there to help.
Thread *Thread::longestStarving() {
  Thread *longest = nullptr;
  for (int level = 0; level < kNormalLevel; ++level) {
    for (auto &thread : *RunQueue[level]) {
      if (thread.process_->isSystem()) {
        continue;
      }
      if (!longest || (thread.readySince_ < longest->readySince_)) {
        longest = &thread;
      }
      break;
    }
  }
  return longest;
}

uint64_t Thread::rescueDue() {
  auto *thread = longestStarving();
  return thread ? std::max(thread->readySince_ + kStarvingAfter, NextRescue) : kNoDeadline;
}

void Thread::rescueStarving() {
  auto due = rescueDue();
  if (due == kNoDeadline) {
    return;
  }

  auto now = getMonotonicTicks();
  if (now < due) {
    return;
  }

  auto *thread = longestStarving();
  NextRescue = now + kRescueSpacing;
  ++Rescued;
  thread->rescued_ = true;
  thread->updateBoost();
  relevel(*thread);
  passOn(*thread);
}

// Without this a rescued thread could keep its processor well past its slice: schedule() preempts
// the thread at a level that has had the most, which can be one on another processor. At its own
// level again, the rescued one is below whatever waits at the normal level, and is preempted first.
void Thread::endSpentRescues() {
  if (!Rescued) {
    return;
  }

  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    auto *running = pcb(i)->currentThread;
    if (!running || !running->rescued_) {
      continue;
    }

    auto had = running->virtualRuntime_ + quantumOf(pcb(i));
    if (had >= running->virtualDeadline_) {
      endRescue(*running);
    } else if (i == currentPcb()->number) {
      // The timer armed for the end of the slice may have been given up for an earlier deadline,
      // the one that led here.
      requestPreemption(getMonotonicTicks() + (running->virtualDeadline_ - had));
    }
  }
}

void Thread::armRescue() {
  auto due = rescueDue();
  if (due == kNoDeadline) {
    return;
  }

  // Asked for already, and still covered: withdrawing an earlier deadline leaves none.
  auto &self = *currentPcb();
  auto &armed = self.rescueAt;
  if ((armed.load(std::memory_order_relaxed) == due) && (self.schedulerDeadline.load() <= due)) {
    return;
  }

  // Stored first: the timer interrupt keeps asking for what is stored until it is due.
  armed.store(due, std::memory_order_relaxed);
  requestPreemption(due);
}

void Thread::endRescue(Thread &thread) {
  if (!thread.rescued_) {
    return;
  }

  --Rescued;
  thread.rescued_ = false;
  thread.updateBoost();
  relevel(thread);
  passOn(thread);
}

void Thread::updateBoost() {
  auto level = rescued_ ? kNormalLevel : 0;
  for (int donated = kMaxPriority; donated > level; --donated) {
    if (donations_[donated]) {
      level = donated;
    }
  }
  boost_.store(level, std::memory_order_relaxed);
}

bool Thread::passOn(Thread &thread) {
  static_assert(sizeof(donations_) / sizeof(donations_[0]) == kMaxPriority + 1);

  bool moved = false;
  auto *donor = &thread;
  for (int passed = 0; donor->owner_ && (passed < kLongestChain); ++passed) {
    auto &owner = *donor->owner_;
    int level = donor->getAbsolutePriority();
    if (level == donor->donated_) {
      break;
    }

    if (donor->donated_ >= 0) {
      --owner.donations_[donor->donated_];
    }
    ++owner.donations_[level];
    donor->donated_ = level;

    // Stops where a level does not change, which also ends a walk around a deadlock's circle.
    auto before = owner.getAbsolutePriority();
    owner.updateBoost();
    moved |= relevel(owner);
    if (owner.getAbsolutePriority() == before) {
      break;
    }
    donor = &owner;
  }
  return moved;
}

Thread::Donation::Donation(ThreadRef owner) : owner_(std::move(owner)) {
  auto *self = currentThread();
  if (owner_.get() == self) {
    owner_.reset();
  }
  if (!owner_) {
    return;
  }

  bool moved;
  {
    Spinlock::Region lock(SchedulerLock);
    self->owner_ = owner_.get();
    moved = passOn(*self);
  }

  if (moved) {
    schedule();
  }
}

Thread::Donation::~Donation() {
  if (!owner_) {
    return;
  }

  auto *self = currentThread();
  bool moved = false;
  {
    Spinlock::Region lock(SchedulerLock);
    --owner_->donations_[self->donated_];
    self->donated_ = -1;
    self->owner_ = nullptr;

    auto before = owner_->getAbsolutePriority();
    owner_->updateBoost();
    if (owner_->getAbsolutePriority() != before) {
      moved = relevel(*owner_);
      moved |= passOn(*owner_);
    }
  }

  // Lowering a thread that is running may leave it below one that is queued.
  if (moved) {
    schedule();
  }
}

uint64_t Thread::currentSlice() {
  return (getAbsolutePriority() > ownLevel()) ? std::min(slice_, uint64_t{kNormalSlice}) : slice_;
}

uint64_t rescueTimer(uint64_t now) {
  auto &armed = currentPcb()->rescueAt;
  auto due = armed.load(std::memory_order_relaxed);
  if (!due) {
    return kNoDeadline;
  }
  if (now < due) {
    return due;
  }

  // The interrupt goes on to ask for the scheduler, which gives the slice.
  armed.store(0, std::memory_order_relaxed);
  return kNoDeadline;
}

// Moves a thread to the level its priority now gives, if it is competing at another. A thread that
// is not competing (waiting, suspended, or never started) joins the right level when it next
// becomes ready, so there is nothing to move.
//
// A queued thread changes queues. A running thread, or one between selectThread and completeSwitch,
// only changes the level it is counted against, which completeSwitch reads when it requeues it.
//
// Joining the new level starts the thread at that level's clock, since its virtual runtime was
// measured on the old one. The quantum in progress is charged to the new level when it ends, which
// slightly misstates both clocks; correcting that would mean charging at every change.
//
// The scheduler lock must be held.
bool Thread::relevel(Thread &thread) {
  if (!thread.competing_) {
    return false;
  }

  int level = thread.getAbsolutePriority();
  if (level == thread.fairLevel_) {
    return false;
  }

  auto queued = thread.ThreadQueueHook::is_linked();
  if (queued) {
    RunQueue[thread.fairLevel_]->erase(ThreadQueue::s_iterator_to(thread));
  }

  leaveFair(thread);
  joinFair(thread, level);

  if (queued) {
    enqueue(thread, level);
  }

  return true;
}

void Thread::setPriority(Priority priority) {
  bool moved;

  {
    Spinlock::Region lock(SchedulerLock);
    priority_.store(priority, std::memory_order_relaxed);
    moved = relevel(*this);
    moved |= passOn(*this);
  }

  // A raised thread may now outrank a running one, or a lowered running thread a queued one.
  if (moved) {
    schedule();
  }
}

void Thread::setProcessPriority(Process &process, Process::Priority priority) {
  // Stored under the lock before the threads are listed. A thread joining a level concurrently
  // either reads the new value under the same lock, or joined before the store and is in the
  // snapshot below; relevelling a thread already at the right level does nothing.
  {
    Spinlock::Region lock(SchedulerLock);
    process.priority_.store(priority, std::memory_order_relaxed);
  }

  // threads() takes the process's lock and releases it before returning, so it is never held with
  // the scheduler lock.
  bool moved = false;
  for (const auto &thread : process.threads()) {
    Spinlock::Region lock(SchedulerLock);
    moved |= relevel(*thread);
    moved |= passOn(*thread);
  }

  if (moved) {
    schedule();
  }
}

#ifdef DBG
uint_fast32_t Thread::competitorsAt(int level) {
  Spinlock::Region lock(SchedulerLock);
  return Fair[level].competitors;
}

int Thread::competingLevel(Thread &thread) {
  Spinlock::Region lock(SchedulerLock);
  return thread.competing_ ? thread.fairLevel_ : -1;
}
#endif

void Thread::start() {
  // Compare-and-exchange because requestTerminate claims a never-started thread from the same
  // state. Exactly one wins: either the thread runs and dies at its first return to ring three, or
  // it goes straight to the reaper and this throws.
  std::underlying_type<State>::type expected = State::kSuspended;
  if (!state_.compare_exchange_strong(expected, State::kReady)) {
    throw InvalidOperationException();
  }

  // From here its state is what it reaches ring three with, not prepareKernelStack's frame. A
  // suspension of it or its process, including one made before this, stops it at its first return
  // to ring three; see kernel/exceptions.md.
  {
    Spinlock::Region lock(lock_);
    started_ = true;
  }
  updateStop();

  reference();
  noteWake(ObjectType::kThread);
  addToRunQueue();
}

void Thread::requestTerminate() {
  // Sequentially consistent, like the state accesses below, since Object::waitMultiple relies on
  // the order: a thread entering a wait publishes WaitProcessing and then reads this flag, so
  // whichever of the two goes second sees what the other did.
  terminate_.store(true);

  // A process ending itself: the calling thread is one of those being terminated. It is running,
  // and its own trap return checks the flag. Callers that know they are ending their own process
  // terminate themselves directly instead.
  if (this == currentThread()) {
    return;
  }

  // A thread that was never started has no reference of its own, is on no run queue and will never
  // reach a trap return. Hand it straight to the reaper.
  //
  // The exchange ensures this happens once if two exits race.
  std::underlying_type<State>::type suspended = State::kSuspended;
  if (state_.compare_exchange_strong(suspended, State::kTerminated)) {
    reference();
    reapThread(this);
    return;
  }

  // Any other thread must run again before it dies, since it may hold kernel state only it can
  // unwind. Get it to a return to ring three, where the flag is checked.
  //
  // This follows Object::wake's state transitions without the wait block bookkeeping: the thread
  // clears its own blocks when it resumes, and this abandons the wait rather than satisfying it.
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
    // Woken with nothing signalled. The wait returns unsatisfied, the system call unwinds as on a
    // timeout, and the thread dies at the trap return.
    addToRunQueue();
    return;
  }

  // Running on some processor. Interrupt it so the thread reaches a trap return promptly. That only
  // ends a thread running in ring three: one in a system call continues it, and if that reaches a
  // wait, Object::waitMultiple sees the flag and returns at once.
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
    // Everything below frees memory, and a thread ending because memory ran out must still be able
    // to run it. The region closes before the thread is descheduled, which does not return.
    MemoryReserve::Region reserve;

    // Remove all wait blocks as if a wait is being abandoned.
    processWaitBlocks(true);

    // Terminated threads are in the signalled state.
    signal();
  }

  // Ask to be descheduled. A Terminating thread is never requeued, and completeSwitch hands it to
  // the reaper once the processor is off this stack. Nothing the reaper does is safe while a
  // processor is still on the thread's stack.
  //
  // The reference taken by Thread::start goes with it. The kernel stack and address space are freed
  // from elsewhere. The thread stays in its process's list until the reaper removes it, which keeps
  // the process alive while the scheduler still needs its page directory to run the code below.
  state_.store(State::kTerminating, std::memory_order_release);
  invokeScheduler(-1);

  // The scheduler interrupt ends this thread, and it cannot arrive with interrupts off, which is
  // how the trap return and exception handlers get here. This thread is never selected again.
  idleForever();
}
size_t Thread::kernelStackBytes() { return size_t{kMKernelStackPages} * kPageSize; }

} // namespace desktop::kernel
