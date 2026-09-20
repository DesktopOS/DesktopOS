/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Out-of-memory victim selection self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/address_space.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>

#ifdef DBG
namespace desktop::kernel {

// Which process an out-of-memory kill would end.
//
// Here rather than in the test suite because reaching Process::largest() from user space means
// emptying the machine, and emptying the machine refuses allocations in every service at once. What
// that used to test is the one line below: whether the ranking prefers the process that would give
// the most back, and whether it passes over the ones it must.
//
// The counters are written directly rather than by mapping memory, so that the sizes are the
// test's and not whatever the machine happened to be doing. Nothing here has a thread, which is
// what makes it safe to leave them at a size no real process would be.
void processLargestSelfTest() {
  constexpr uint64_t kSmall = 1000;
  constexpr uint64_t kLarge = 4000;

  auto small = Process::create("LargestTestSmall");
  auto large = Process::create("LargestTestLarge");

  small->addressSpace().private_ = kSmall;
  large->addressSpace().private_ = kLarge;

  // Whatever else is running, these two are larger than it: the suite reaches this before anything
  // has had a chance to grow, and a real process that outgrew them would make the answer below the
  // machine's rather than the test's. Checked rather than assumed, because a wrong answer here
  // would read as a wrong ranking.
  auto ranked = Process::largest();
  if (!ranked) {
    panic("Nothing was ranked largest on a machine with processes on it");
  }

  if (ranked.get() != large.get()) {
    if (ranked.get() != small.get()) {
      DbgPrintf("Victim selection skipped: %s holds more than the test's processes do",
                ranked->getImageName().c_str());
      return;
    }

    panic("Victim selection preferred the smaller of two processes");
  }

  // A process on its way out is passed over: its memory is already coming back, and ending it again
  // returns nothing while leaving whatever faulted still short. This is the case that used to end a
  // service, reached here by naming the state rather than by racing a real teardown.
  large->state_ = Process::State::kExiting;
  if (Process::largest().get() == large.get()) {
    panic("Victim selection chose a process that was already exiting");
  }

  large->state_ = Process::State::kRunning;

  // And compressed memory counts as what it occupies. Giving the small one enough store to pass the
  // large one's pages has to move the answer, or compressing would be a way to hide from the killer
  // rather than a way to be smaller.
  small->addressSpace().compressedBytes_ = (kLarge - kSmall + 1) * kPageSize;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection ignored the store a process's compressed pages occupy");
  }

  // Put back before the processes are dropped, so that nothing downstream of teardown is reading
  // counters that never described any memory.
  small->addressSpace().private_ = 0;
  small->addressSpace().compressedBytes_ = 0;
  large->addressSpace().private_ = 0;

  DbgPrintf("Victim selection ranks by what ending a process returns and passes over one exiting");
}

} // namespace desktop::kernel
#endif
