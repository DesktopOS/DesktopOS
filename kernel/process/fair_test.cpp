/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Fair scheduling self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <vector>

#ifdef DBG
namespace desktop::kernel {

namespace {

std::atomic<bool> FairStop;

// A thread that never gives a processor up on its own, so the only way off one is the scheduler
// taking it away. The counter is what it has to show for the time it was given.
struct Spinner {
  std::atomic_uint_fast64_t turns{0};
};

int fairSpinner(void *context) {
  auto *spinner = static_cast<Spinner *>(context);

  while (!FairStop.load(std::memory_order_relaxed)) {
    spinner->turns.fetch_add(1, std::memory_order_relaxed);
  }

  return 0;
}

// Threads at one level, all of them spinning, and what each was given.
struct Competition {
  std::vector<ThreadRef> threads;
  std::vector<std::unique_ptr<Spinner>> spinners;
};

Competition startSpinners(unsigned count, Thread::Priority priority, Thread::Latency latency) {
  Competition competition;

  for (unsigned i = 0; i < count; ++i) {
    competition.spinners.push_back(std::make_unique<Spinner>());

    auto thread = Thread::create(fairSpinner, competition.spinners.back().get());
    thread->setPriority(priority);
    thread->setLatency(latency);
    thread->start();
    competition.threads.push_back(thread);
  }

  return competition;
}

void stopSpinners(Competition &competition) {
  FairStop.store(true, std::memory_order_relaxed);

  for (const auto &thread : competition.threads) {
    if (!thread->wait(5000000)) {
      panic("A fair scheduling spinner never finished");
    }
  }
}
} // namespace

// That a thread asking for a short slice is served promptly by a level full of threads asking for
// long ones, and that threads asking for the same thing are served equally.
//
// Neither can be asked from user space, which has no system call for a priority or a latency. Both
// are about what happens *inside* one priority level, which is where nearly every thread in the
// system is: strict priority separates the levels, so a test that gave the sleeping thread a higher
// priority would be measuring the priority and not the fair scheduler.
void fairSchedulingSelfTest() {
  auto self = Thread::current();
  auto previousPriority = self->getPriority();
  auto previousLatency = self->getLatency();

  // Equal shares first. Every processor is busy with threads that want the same thing, so what each
  // of them gets should be what the others get.
  FairStop.store(false, std::memory_order_relaxed);
  self->setLatency(Thread::Latency::kBackground);

  auto equal = startSpinners(processorCount() * 2, previousPriority, Thread::Latency::kNormal);

  // What each had before the window, because the threads are started one after another and the
  // first of them has been running while the rest were still being built. The totals say how long
  // each has existed as much as what it was given; the difference across one window is what was
  // divided.
  std::vector<uint64_t> before;
  for (const auto &thread : equal.threads) {
    before.push_back(thread->getProcessorMicroseconds());
  }

  // Long enough that a slice apiece is a small part of it, so that the division and not the
  // granularity is what the spread measures.
  sleep(200000);

  uint64_t least = UINT64_MAX;
  uint64_t most = 0;
  for (size_t i = 0; i < equal.threads.size(); ++i) {
    auto had = equal.threads[i]->getProcessorMicroseconds() - before[i];
    least = std::min(least, had);
    most = std::max(most, had);
  }

  stopSpinners(equal);

  // A starved thread is what this is looking for, and a starved thread has nothing at all. The
  // bound is loose against what an even division measures -- around a sixth of a spread over a
  // window this long -- because the run is short and the machine is emulated. What it rules out is
  // a thread the level kept coming back to at the expense of another, which is what every way of
  // getting this wrong has looked like: each one left some thread holding a processor for the whole
  // window while another had none of one.
  if (!least || (most > (least * 2))) {
    char message[128];
    snprintf(message, sizeof(message),
             "Threads sharing a level were given %llu and %llu microseconds",
             static_cast<unsigned long long>(least), static_cast<unsigned long long>(most));
    panic(message);
  }

  DbgPrintf("A level divided %u ways gave its threads between %llu and %llu us",
            static_cast<unsigned>(equal.threads.size()), static_cast<unsigned long long>(least),
            static_cast<unsigned long long>(most));

  // Then latency. The same level, but this thread wants a processor back quickly and everything
  // holding one is content to wait.
  FairStop.store(false, std::memory_order_relaxed);
  self->setLatency(Thread::Latency::kInteractive);

  auto background = startSpinners(processorCount(), previousPriority, Thread::Latency::kBackground);

  constexpr uint64_t kSleep = 2000;
  constexpr unsigned kRounds = 16;

  // The best round, for the reason process/wakeup_test.cpp takes one: everything in the way adds
  // time and none of it gives any back.
  uint64_t lowest = UINT64_MAX;
  for (unsigned round = 0; round < kRounds; ++round) {
    auto started = getMonotonicTicks();
    sleep(kSleep);
    auto elapsed = getMonotonicTicks() - started;

    lowest = std::min(lowest, (elapsed > kSleep) ? (elapsed - kSleep) : 0);
  }

  stopSpinners(background);
  self->setLatency(previousLatency);

  // Below the slice the threads it waited behind asked for, which is what the deadline comparison
  // buys: without it a wakeup at a thread's own level waits for whatever the running thread was
  // given, and the fixed quantum that used to decide was ten milliseconds whatever either of them
  // was for.
  constexpr uint64_t kLimit = 6000;
  if (lowest > kLimit) {
    char message[128];
    snprintf(message, sizeof(message),
             "An interactive thread waited %llu us behind background threads at its own level",
             static_cast<unsigned long long>(lowest));
    panic(message);
  }

  DbgPrintf("An interactive thread was served in %llu us by a level of background threads",
            static_cast<unsigned long long>(lowest));
}
} // namespace desktop::kernel
#endif
