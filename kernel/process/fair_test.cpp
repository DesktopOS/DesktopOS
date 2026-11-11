/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// A thread that never yields, so it only leaves a processor when preempted. The counter records how
// much time it got.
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

// Threads at one level, all spinning, and what each received.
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

// Checks that a thread with a short slice is served promptly by a level full of threads with long
// ones, and that threads with equal requests are served equally.
//
// Run at boot, before user space starts, so the level holds only the test's threads: from user
// space the services sharing it would make the division unmeasurable. Both concern behavior within
// one priority level, where nearly every thread is: giving the sleeping thread a higher priority
// would test strict priority, not the fair scheduler.
void fairSchedulingSelfTest() {
  auto self = Thread::current();
  auto previousPriority = self->getPriority();
  auto previousLatency = self->getLatency();

  // Equal shares first. Every processor is busy with identical threads, so each should get the
  // same.
  FairStop.store(false, std::memory_order_relaxed);
  self->setLatency(Thread::Latency::kBackground);

  auto equal = startSpinners(processorCount() * 2, previousPriority, Thread::Latency::kNormal);

  // Record each thread's total before the window: the threads started one after another, so totals
  // reflect how long each has existed. The difference across the window is what was divided.
  std::vector<uint64_t> before;
  for (const auto &thread : equal.threads) {
    before.push_back(thread->getProcessorMicroseconds());
  }

  // Long enough that one slice each is a small part of it, so the spread measures the division
  // rather than the granularity.
  sleep(200000);

  uint64_t least = UINT64_MAX;
  uint64_t most = 0;
  for (size_t i = 0; i < equal.threads.size(); ++i) {
    auto had = equal.threads[i]->getProcessorMicroseconds() - before[i];
    least = std::min(least, had);
    most = std::max(most, had);
  }

  stopSpinners(equal);

  // The failure being looked for is a starved thread, which gets nothing at all. The bound is loose
  // compared with the spread an even division produces (around a sixth over a window this long),
  // because the run is short and the machine emulated. It catches a level repeatedly favoring one
  // thread over another, which is how every bug here has shown up: some thread held a processor for
  // the whole window while another had none.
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

  // Then latency. Same level, but this thread wants the processor back quickly and the others do
  // not mind waiting.
  FairStop.store(false, std::memory_order_relaxed);
  self->setLatency(Thread::Latency::kInteractive);

  auto background = startSpinners(processorCount(), previousPriority, Thread::Latency::kBackground);

  constexpr uint64_t kSleep = 2000;
  constexpr unsigned kRounds = 16;

  // Take the best round, as process/wakeup_test.cpp does: everything in the way only adds time.
  uint64_t lowest = UINT64_MAX;
  for (unsigned round = 0; round < kRounds; ++round) {
    auto started = getMonotonicTicks();
    // With no slack, so what is measured is the wake, not how late the timer was allowed to be.
    sleep(kSleep, 0);
    auto elapsed = getMonotonicTicks() - started;

    lowest = std::min(lowest, (elapsed > kSleep) ? (elapsed - kSleep) : 0);
  }

  stopSpinners(background);
  self->setLatency(previousLatency);

  // Below the slice of the threads it waited behind, which is what the deadline comparison
  // achieves: without it, a wakeup at the same level waits for the running thread's whole slice.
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
