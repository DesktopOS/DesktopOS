/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// A thread that never yields, so it only leaves a processor when the scheduler preempts it. The
// flag is atomic because the compiler may delete a loop that reads nothing.
int wakeupSpinner(void *) {
  while (!SpinnersStop.load(std::memory_order_relaxed)) {
  }

  return 0;
}
} // namespace

// Checks that a thread outranking everything running gets a processor promptly.
//
// This cannot be tested from user space, which cannot reach the critical level the sleeping thread
// needs above the kernel's own threads, and cannot be verified by reading the code, since it
// measures the whole path from a timer expiring to the thread running.
//
// The setup must leave the lowest-priority running thread on a processor it has only just been
// given, since that is the thread schedule() picks and whose slice it weighs. Processors full of
// equal threads that have run for a while would be preempted regardless, so that setup proves
// nothing.
//
// So: one spinner below everything else, and one fewer than the processor count above it but below
// the kernel's own threads. The low spinner is then the only thread without a processor, so
// sleeping hands it this thread's processor, and when the deadline passes it is the only candidate
// to preempt, having held the processor for exactly the length of the sleep.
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

  // Short enough that the wake falls well within the victim's slice, and the whole test takes a few
  // tens of milliseconds.
  constexpr uint64_t kSleep = 2000;
  constexpr unsigned kRounds = 8;

  // Take the best round rather than the average. Everything in the way (the timer's DPC, the
  // switch, the host descheduling the VM) only adds time, so the minimum contains the least noise,
  // and a delay this test is looking for would appear in every round.
  uint64_t lowest = UINT64_MAX;
  for (unsigned round = 0; round < kRounds; ++round) {
    auto started = getMonotonicTicks();
    // With no slack, so what is measured is the wake, not how late the timer was allowed to be.
    sleep(kSleep, 0);
    auto elapsed = getMonotonicTicks() - started;

    lowest = std::min(lowest, (elapsed > kSleep) ? (elapsed - kSleep) : 0);
  }

  SpinnersStop.store(true, std::memory_order_relaxed);

  // Restore this thread's priority first, so waiting for the spinners is not a top-priority thread
  // waiting on bottom-priority ones.
  self->setPriority(previous);

  for (const auto &spinner : spinners) {
    if (!spinner->wait(5000000)) {
      panic("A wakeup preemption spinner never finished");
    }
  }

  // Well above the wake path's cost and well below the delay of a broken scheduler, which waits for
  // the running thread's slice to end (several milliseconds).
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
