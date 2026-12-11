/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Priority change self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <cstdio>
#include <vector>

#ifdef DBG
namespace desktop::kernel {
namespace {

std::atomic<bool> PriorityStop;

// A thread that never yields, so it only leaves a processor when preempted, and only gets one when
// nothing above it is ready. Counts its turns around the loop if given a counter.
//
// Progress is counted here rather than read from the thread's processor time, which is charged only
// when the thread is switched off: a thread alone at the top level keeps its processor and would
// appear never to have run.
int prioritySpinner(void *context) {
  auto *turns = static_cast<std::atomic_uint_fast64_t *>(context);

  while (!PriorityStop.load(std::memory_order_relaxed)) {
    if (turns) {
      turns->fetch_add(1, std::memory_order_relaxed);
    }
  }

  return 0;
}

ThreadRef startSpinner(Thread::Priority priority, std::atomic_uint_fast64_t *turns = nullptr) {
  auto thread = Thread::create(prioritySpinner, turns);
  thread->setPriority(priority);
  thread->start();
  return thread;
}

void stopSpinners(std::vector<ThreadRef> &spinners) {
  PriorityStop.store(true, std::memory_order_relaxed);

  for (const auto &spinner : spinners) {
    if (!spinner->wait(5000000)) {
      panic("A priority spinner never finished");
    }
  }

  spinners.clear();
  PriorityStop.store(false, std::memory_order_relaxed);
}

[[noreturn]] void fail(const char *what, long long value) {
  char message[128];
  snprintf(message, sizeof(message), "%s (%lld)", what, value);
  panic(message);
}

// How long a thread that should now hold a processor is watched. A thread the change failed to move
// stays below spinners that never block, so it makes no progress at all, which leaves the check
// free of any rate the emulated machine might not reach.
constexpr uint64_t kWindow = 20000;

// Whether a thread made progress during a window.
void expectRuns(std::atomic_uint_fast64_t &turns, const char *what) {
  auto before = turns.load(std::memory_order_relaxed);
  sleep(kWindow);

  if (turns.load(std::memory_order_relaxed) == before) {
    fail(what, static_cast<long long>(before));
  }
}
} // namespace

// Every processor is kept busy with spinners at one level, and a thread below them is left queued
// and starving. Each check changes a priority, and passes if the starving thread then runs. Without
// the move, it stays on the queue it joined until it next blocks, which a spinner never does.
//
// This thread runs above all of it so it can observe and stop the spinners, and sleeps to give its
// processor up. Nothing in user space has started yet, so the levels used here hold only the
// kernel's own threads, and level 0 none that compete: the idle threads never queue.
void prioritySelfTest() {
  auto self = Thread::current();
  auto previous = self->getPriority();
  self->setPriority(Thread::Priority::kCritical);

  // An ending thread wakes those waiting for it before it stops competing, so with one processor
  // the last of a test's may still be due to run.
  auto expectLevelZeroEmpty = [](const char *what) {
    for (int tries = 0; Thread::competitorsAt(0) && (tries < 100); ++tries) {
      sleep(1000);
    }
    if (auto competitors = Thread::competitorsAt(0)) {
      fail(what, static_cast<long long>(competitors));
    }
  };

  expectLevelZeroEmpty("Threads compete at level 0 before the test");
  std::vector<ThreadRef> spinners;
  std::atomic_uint_fast64_t turns{0};

  // A queued thread raised above the running ones takes a processor from them, and the count moves
  // with it from its old level to its new one.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    spinners.push_back(startSpinner(Thread::Priority::kLow));
  }

  auto raised = startSpinner(Thread::Priority::kIdle, &turns);
  spinners.push_back(raised);

  auto queuedAt = Thread::competingLevel(*raised);
  if (queuedAt != 0) {
    fail("An idle spinner competed at the wrong level", queuedAt);
  }

  auto before = Thread::competitorsAt(0);
  raised->setPriority(Thread::Priority::kNormal);

  auto movedTo = Thread::competingLevel(*raised);
  if (movedTo != raised->getAbsolutePriority()) {
    fail("A raised thread competed at its old level", movedTo);
  }

  if (Thread::competitorsAt(0) != before - 1) {
    fail("A raised thread stayed counted at its old level", Thread::competitorsAt(0));
  }

  expectRuns(turns, "A queued thread raised above the running ones was not run");
  stopSpinners(spinners);

  // A running thread lowered below a queued one gives up its processor. The spinners start at the
  // process's level and the starving thread one below them; lowering every spinner beneath it
  // leaves the starving thread outranking them all.
  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    spinners.push_back(startSpinner(Thread::Priority::kNormal));
  }

  spinners.push_back(startSpinner(Thread::Priority::kLow, &turns));

  // Let every spinner reach a processor before lowering them, so the change is made to running
  // threads rather than queued ones.
  sleep(kWindow / 4);
  for (size_t i = 0; i + 1 < spinners.size(); ++i) {
    spinners[i]->setPriority(Thread::Priority::kIdle);
  }

  expectRuns(turns, "A queued thread was not run when the running ones were lowered below it");
  stopSpinners(spinners);

  // A process's threads move with it. The thread is a kernel thread in a process of its own, which
  // runs in that process's empty address space as the kernel half is shared, so that changing the
  // process's priority moves no kernel thread but this one.
  auto process = Process::create("priority-test");
  process->setPriority(Process::Priority::kIdle);

  for (uint_fast32_t i = 0; i < processorCount(); ++i) {
    spinners.push_back(startSpinner(Thread::Priority::kLow));
  }

  auto follower =
      (new Thread(Object::allocateId(), process.get(), prioritySpinner, &turns, nullptr, nullptr))
          ->makeShared<Thread>();
  process->addThread(follower.get());
  follower->start();
  spinners.push_back(follower);

  process->setPriority(Process::Priority::kNormal);
  if (follower->getAbsolutePriority() != static_cast<int>(Process::Priority::kNormal)) {
    fail("A thread's level did not follow its process", follower->getAbsolutePriority());
  }

  expectRuns(turns, "A thread whose process was raised was not run");
  stopSpinners(spinners);

  self->setPriority(previous);

  // Every thread here has ended, so whatever moved through level 0 leaves it.
  expectLevelZeroEmpty("Threads compete at level 0 after the test");

  DbgPrintf("Priority changes moved queued, running and process threads between levels");
}
} // namespace desktop::kernel
#endif
