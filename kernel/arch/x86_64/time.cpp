/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Time support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/time.h>
#include <cstdio>
#include <iterator>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/timer.h>
#include <x86intrin.h>

namespace desktop::kernel {

static std::atomic<uint64_t> NextDueTime(-1);
uint64_t RealtimeClockOffset;
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)
Spinlock TimerQueueLock(Irql::kTimer);
uint64_t TscCyclesInOneMicrosecond;

// How often this processor says it is still running, in microseconds, and when it last did. Zero
// unless the boot command line asked, because a working machine has nothing to learn from it.
//
// Bring-up only, and worth the handful of lines for one reason: timers are processed here and
// nowhere else, so a machine that has stopped saying this has stopped running timers for every
// program on it, and one that keeps saying it while a program waits forever has a problem somewhere
// that is not the clock. Those are very different faults and nothing else distinguishes them on a
// machine whose only output is its screen.
uint64_t HeartbeatInterval;
static uint64_t LastHeartbeat;

// Heartbeats in a row with nothing running before the machine is asked to say what every thread is
// waiting for. Several rather than one, because a machine between two pieces of work is idle too.
static constexpr unsigned kIdleHeartbeatsBeforeDump = 3;
static unsigned IdleHeartbeats;

// What every thread on the machine is doing, once the machine has stopped doing anything.
//
// A deferred call rather than the timer handler itself: walking the process list takes locks a
// thread can be holding at a lower level, and taking one of those from an interrupt on the only
// processor there is would spin against its own holder forever.
//
// The count of ready threads is the reason this exists. Every processor idle while a thread is
// ready is the scheduler having lost one; every thread waiting instead means a signal nobody sent,
// which is a different fault in a different place. Nothing else distinguishes them from outside.
static void dumpIdleMachine(void *context) {
  // A processor's idle thread is ready whenever that processor is running something else: it is
  // marked ready and deliberately not queued, because it is reached through the control block.
  // Counting those as ready would put a number in the report that is never zero and never means
  // anything, and would hide the one that does.
  uint64_t idleThreads[16];
  size_t idleThreadCount = 0;
  for (uint_fast32_t i = 0; (i < NumProcessors) && (idleThreadCount < std::size(idleThreads));
       ++i) {
    if (auto &thread = pcb(static_cast<int>(i))->idleThread) {
      idleThreads[idleThreadCount++] = thread->getId();
    }
  }

  auto isIdleThread = [&](uint64_t id) {
    for (size_t i = 0; i < idleThreadCount; ++i) {
      if (idleThreads[i] == id) {
        return true;
      }
    }

    return false;
  };

  desktop::ProcessListEntry entries[8];
  size_t starting = 0;
  size_t ready = 0;
  size_t running = 0;
  size_t waiting = 0;
  size_t ending = 0;
  size_t processes = 0;

  for (uint64_t after = 0;;) {
    auto found = Process::list(after, entries, std::size(entries));
    if (!found) {
      break;
    }

    for (size_t i = 0; i < found; ++i) {
      ++processes;
      after = entries[i].id + 1;

      char states[128];
      size_t used = 0;
      desktop::ThreadListEntry threads[8];

      for (uint64_t next = 0;;) {
        size_t reported = 0;
        if (!Process::listThreads(entries[i].id, next, threads, std::size(threads), reported) ||
            !reported) {
          break;
        }

        for (size_t t = 0; t < reported; ++t) {
          next = threads[t].id + 1;

          const char *name = "?";
          switch (threads[t].state) {
          case desktop::ThreadListState::kStarting:
            ++starting;
            name = "starting";
            break;
          case desktop::ThreadListState::kReady:
            if (isIdleThread(threads[t].id)) {
              name = "idle-ready";
              break;
            }

            ++ready;
            name = "READY";
            break;
          case desktop::ThreadListState::kRunning:
            ++running;
            name = "running";
            break;
          case desktop::ThreadListState::kWaiting:
            ++waiting;
            name = "waiting";
            break;
          case desktop::ThreadListState::kEnding:
            ++ending;
            name = "ending";
            break;
          }

          if (used + 1 < sizeof(states)) {
            auto written =
                snprintf(states + used, sizeof(states) - used, " %llu:%s/%llu",
                         static_cast<unsigned long long>(threads[t].id), name,
                         static_cast<unsigned long long>(threads[t].processorMicroseconds));
            if (written > 0) {
              used += static_cast<size_t>(written);
            }
          }
        }
      }

      DbgPrintf("Idle: process %llu (%.*s):%s", static_cast<unsigned long long>(entries[i].id),
                static_cast<int>(entries[i].nameLength), entries[i].name, used ? states : " none");
    }
  }

  // What schedule() sees when it decides what to do about a queued thread. It prefers an idle
  // processor, and calls one idle by comparing the control block's current thread against its idle
  // thread -- a different question from the thread's own state, which is what the lines above
  // report. If those two disagree, they disagree here. The quantum is the other half of the
  // decision: below kMinQuantum it asks for a timer and preempts nothing.
  for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
    auto *block = pcb(static_cast<int>(i));
    auto *current = block->currentThread;
    auto *idle = block->idleThread.get();
    auto start = block->quantumStart.load(std::memory_order_relaxed);
    auto now = getMonotonicTicks();

    DbgPrintf("Idle: processor %u runs thread %llu, idle thread is %llu, %s, quantum %llu us",
              static_cast<unsigned>(i),
              static_cast<unsigned long long>(current ? current->getId() : 0),
              static_cast<unsigned long long>(idle ? idle->getId() : 0),
              (current && (current == idle)) ? "counted idle" : "NOT COUNTED IDLE",
              static_cast<unsigned long long>((now > start) ? (now - start) : 0));
  }

  // Last, so that it is the newest thing on a screen that wraps. The queued count is what the ready
  // count has to be read against: ready threads with nothing on a run queue are threads the
  // scheduler has lost, and ready threads that are queued are threads it is not choosing. Only the
  // second is a scheduler that still knows about them.
  DbgPrintf("Idle: %zu process(es), threads %zu waiting, %zu ready, %zu running, %zu starting, "
            "%zu ending; run queues hold %zu",
            processes, waiting, ready, running, starting, ending, queuedThreadCount());
}

static Dpc IdleDumpDpc(dumpIdleMachine);

void processTimers(void *context) {
  assert(currentPcb()->number == 0);

  auto now = getMonotonicTicks();

  auto previous = TimerQueueLock.acquire();
  while (!TimerQueueMin.empty()) {
    auto timer = TimerQueueMin.begin();

    // Stop processing timers once the minimum expiration time is beyond the current time. Set
    // a CPU timer for the earlier max expiration time.
    //
    // The expiration is read out before the lock goes, and the lock goes before the timer is asked
    // for: requestTimer queues a deferred procedure call, which is more than a queue lock held at
    // timer level should cover.
    if (timer->getMinExpiration() > now) {
      auto expiration = TimerQueueMax.begin()->getMaxExpiration();
      TimerQueueLock.release(previous);
      requestTimer(expiration);
      return;
    }

    TimerQueueMin.erase(TimerQueueMin.begin());
    auto range = TimerQueueMax.equal_range(*timer);
    for (auto itr = range.first; itr != range.second; ++itr) {
      if (&(*itr) == &(*timer)) {
        TimerQueueMax.erase(itr);
        break;
      }
    }

    TimerQueueLock.release(previous);

    // Reset the timer to its initial state.
    timer->maxExpiration_ = 0;
    timer->minExpiration_ = 0;

    // Signal the timer, thereby awakening all waiters.
    timer->signal();

    // Release the reference taken when the timer was added to the queue.
    timer->close();

    previous = TimerQueueLock.acquire();
  }
  TimerQueueLock.release(previous);
}

static void setTimer(void *context) {
  assert(currentPcb()->number == 0);

  auto next = NextDueTime.load();
  auto now = getMonotonicTicks();

  if (next < now) {
    // If the timer is due in the past, set the APIC timer to fire immediately.
    setApicTimer(0);
  } else {
    // SetApicTimer operates on a millisecond granularity.
    setApicTimer((next - now + 999) / 1000);
  }
}

static Dpc ProcessTimersDpc(processTimers);
static Dpc SetTimerDpc(setTimer);

uint64_t getMonotonicTicks() { return __rdtsc() / TscCyclesInOneMicrosecond; }

uint64_t getRealtimeClock() { return getMonotonicTicks() + RealtimeClockOffset; }

void requestTimer(uint64_t microseconds) {
  for (;;) {
    auto current = NextDueTime.load();

    // If the timer is already set to fire before the desired time, there is no action needed.
    if (current <= microseconds) {
      return;
    }

    // Attempt to update the next due time.
    if (!NextDueTime.compare_exchange_weak(current, microseconds)) {
      _mm_pause();
      continue;
    }

    // Set the timer on the BSP.
    SetTimerDpc.queue(0);
    return;
  }
}

void sleep(uint64_t minTime, uint64_t maxTime) {
  auto timer = currentThread()->timer_;
  timer->set(Timer::Type::kRelative, minTime, maxTime);
  timer->wait();

  // The wait can end without the timer having fired, since a thread asked to terminate is taken out
  // of it. Left armed, it would be a deadline the thread's next wait has to work around.
  timer->cancel();
}

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    _mm_pause();
  }
}

void timerHandler(TrapFrame *frame) {
  assert(currentPcb()->number == 0);

  auto now = getMonotonicTicks();

  // If the next due time is now or in the past, this handler will process all events up to the
  // present time, and the next due time is reset to infinity. Otherwise, set the APIC timer again
  // in case we woke early (i.e. the APIC timer ran fast).
  if (NextDueTime <= now) {
    NextDueTime = -1;
  } else {
    setTimer(nullptr);
  }

  if (HeartbeatInterval && (now - LastHeartbeat >= HeartbeatInterval)) {
    LastHeartbeat = now;

    // Every processor, not just this one. Timers run here, so this is the only place guaranteed to
    // be running and able to ask. What each of them is charged to, and how long each has been idle,
    // separates a machine with nothing left to run -- every processor idle and its idle time
    // climbing -- from one with a processor that will not let go of something, whose figures do not
    // move between two of these lines.
    char processors[200];
    size_t used = 0;
    bool allIdle = true;
    for (uint_fast32_t i = 0; (i < NumProcessors) && (used + 1 < sizeof(processors)); ++i) {
      auto *block = pcb(static_cast<int>(i));
      auto running = block->runningProcessId.load(std::memory_order_relaxed);
      allIdle = allIdle && (running == kIdleProcessor);
      auto idle = block->idleMicroseconds.load(std::memory_order_relaxed);

      auto written =
          (running == kIdleProcessor)
              ? snprintf(processors + used, sizeof(processors) - used, " %u:idle/%llu",
                         static_cast<unsigned>(i), static_cast<unsigned long long>(idle))
              : snprintf(processors + used, sizeof(processors) - used, " %u:process%llu/%llu",
                         static_cast<unsigned>(i), static_cast<unsigned long long>(running),
                         static_cast<unsigned long long>(idle));
      if (written <= 0) {
        break;
      }

      used += static_cast<size_t>(written);
    }

    // And how far off what the timer queue holds is. Always slightly past due on a working machine,
    // because the deferred call that delivers expired timers has not run yet when this does -- so
    // what matters is the size of it. Past due by seconds is a timer that expired and was never
    // delivered, which is a different fault from a queue that is empty because nothing asked.
    auto previous = TimerQueueLock.acquire();
    auto queued = !TimerQueueMin.empty();
    auto due = queued ? TimerQueueMin.begin()->getMinExpiration() : 0;
    TimerQueueLock.release(previous);

    char timer[48];
    if (!queued) {
      snprintf(timer, sizeof(timer), "none");
    } else {
      snprintf(timer, sizeof(timer), "%s%llu us", (due >= now) ? "in " : "past due by ",
               static_cast<unsigned long long>((due >= now) ? (due - now) : (now - due)));
    }

    // Consecutive heartbeats with every processor in its idle thread. One dump per episode, so a
    // machine that is merely quiet says it once and a machine that is stuck says it once too.
    if (allIdle) {
      if (++IdleHeartbeats == kIdleHeartbeatsBeforeDump) {
        IdleDumpDpc.queue(0);
      }
    } else {
      IdleHeartbeats = 0;
    }

    // The level the interrupted code was at, and whether the scheduler's own vector is sitting
    // raised and undelivered. Together they answer the one question a ready thread on an idle
    // processor asks: the vector's class is dispatch, so a processor idling at dispatch level or
    // above can never take it, and the thread it was sent for waits for a processor that is doing
    // nothing. Requested but not delivered is that, in one bit.
    auto pending = readApicRegister(static_cast<ApicRegister>(
                       static_cast<unsigned>(ApicRegister::kInterruptRequest) + 0x10)) &
                   (1u << (kSchedulerVector % 32));

    DbgPrintf(
        "Heartbeat: %llu us, rip %p, cs %lx, irql %llu, scheduler vector %s, cpus%s, timer %s",
        static_cast<unsigned long long>(now), reinterpret_cast<void *>(frame->rip), frame->cs,
        static_cast<unsigned long long>(frame->previousIrql),
        pending ? "RAISED AND UNDELIVERED" : "clear", processors, timer);
  }

  // Process expired timers.
  ProcessTimersDpc.queue();

  // The other reason a timer is ever set. A thread whose quantum is up is preempted from here, and
  // nowhere else: every other path into the scheduler runs because a thread became ready.
  reschedule();
}
} // namespace desktop::kernel
