/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Wakeup preemption self test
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

std::atomic<bool> SpinnersStop;

// A thread that never gives a processor up on its own, so that the only way off one is the
// scheduler taking it away. The flag is read through an atomic because a loop reading nothing is a
// loop the compiler is entitled to delete.
int wakeupSpinner(void *) {
  while (!SpinnersStop.load(std::memory_order_relaxed)) {
  }

  return 0;
}
} // namespace

// That a thread which outranks everything running reaches a processor promptly.
//
// This cannot be asked from user space: no system call sets a priority, so nothing out there can
// build the arrangement the answer depends on. It cannot be read off the code either, because what
// is measured is the whole path from a timer expiring to a thread running again.
//
// The arrangement has to leave the *lowest* priority running anywhere on a processor it has only
// just been given, because that is the one schedule() picks and the quantum it weighs. A machine
// full of threads that have each held a processor for a while is already past the minimum quantum
// and is preempted either way, which is why filling every processor with equals proves nothing.
//
// So: one spinner below everything else, and one fewer than the processor count above it but still
// under the priority the kernel's own threads run at. That leaves the low spinner as the one thread
// with nowhere to run, so sleeping hands it this thread's processor -- and when the deadline passes
// it is the only candidate, holding a processor for exactly the length of the sleep. The minimum
// quantum used to be applied whatever the priorities were, so a wakeup that far inside it waited
// for the remainder.
void wakeupPreemptionSelfTest() {
  auto self = Thread::current();
  auto previous = self->getPriority();

  self->setPriority(Thread::Priority::kCritical);
  SpinnersStop.store(false, std::memory_order_relaxed);

  std::vector<ThreadRef> spinners;
  auto low = Thread::create(wakeupSpinner, nullptr);
  low->setPriority(Thread::Priority::kIdle);
  low->start();
  spinners.push_back(low);

  for (uint_fast32_t i = 1; i < processorCount(); ++i) {
    auto spinner = Thread::create(wakeupSpinner, nullptr);
    spinner->setPriority(Thread::Priority::kLow);
    spinner->start();
    spinners.push_back(spinner);
  }

  // Long enough that the wake is well inside the minimum quantum, and short enough that the whole
  // test is a few tens of milliseconds.
  constexpr uint64_t kSleep = 2000;
  constexpr unsigned kRounds = 8;

  // The best round rather than the average. Everything in the way -- the deferred call the timer
  // signals from, the switch, a host that descheduled the whole machine -- adds time and none of it
  // gives any back, so the smallest measurement is the one least made of something else. A delay
  // this test is looking for is in every round, so it survives taking the minimum.
  uint64_t lowest = UINT64_MAX;
  for (unsigned round = 0; round < kRounds; ++round) {
    auto started = getMonotonicTicks();
    sleep(kSleep);
    auto elapsed = getMonotonicTicks() - started;

    lowest = std::min(lowest, (elapsed > kSleep) ? (elapsed - kSleep) : 0);
  }

  SpinnersStop.store(true, std::memory_order_relaxed);

  // Back first, so that waiting for the spinners is not a thread at the top of the machine waiting
  // for threads at the bottom of it.
  self->setPriority(previous);

  for (const auto &spinner : spinners) {
    if (!spinner->wait(5000000)) {
      panic("A wakeup preemption spinner never finished");
    }
  }

  // Well above what the wake path costs and well below what a broken answer waits out. The failure
  // this separates from is arithmetic rather than close: the wait was the remainder of the fixed
  // minimum quantum this replaced, so it landed near eight milliseconds every time.
  constexpr uint64_t kLimit = 6000;
  if (lowest > kLimit) {
    char message[128];
    snprintf(message, sizeof(message),
             "A thread outranking every processor waited %llu us to be given one",
             static_cast<unsigned long long>(lowest));
    panic(message);
  }

  DbgPrintf("Wakeup preemption reached a critical thread in %llu us past its deadline",
            static_cast<unsigned long long>(lowest));
}
} // namespace desktop::kernel
#endif
