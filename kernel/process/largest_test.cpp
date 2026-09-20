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
  // Page counts no real process could reach, so that what largest() answers is this test's and not
  // whatever else the machine has running. They are written straight into the counters and never
  // describe any memory, which is what makes a number this size safe to use.
  constexpr uint64_t kSmall = uint64_t{1} << 30;
  constexpr uint64_t kLarge = uint64_t{1} << 31;

  auto small = Process::create("LargestTestSmall");
  auto large = Process::create("LargestTestLarge");
  auto &smallSpace = small->addressSpace();
  auto &largeSpace = large->addressSpace();

  smallSpace.private_ = kSmall;
  largeSpace.private_ = kLarge;

  if (Process::largest().get() != large.get()) {
    panic("Victim selection did not choose the process holding the most");
  }

  // A process on its way out is passed over: its memory is already coming back, and ending it again
  // returns nothing while leaving whatever faulted still short. This is the case that used to end a
  // service, reached here by naming the state rather than by racing a real teardown.
  large->state_ = Process::State::kExiting;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection did not pass over a process that was already exiting");
  }

  large->state_ = Process::State::kRunning;

  // And compressed memory counts as what it occupies. Enough store to carry the small one past the
  // large one's pages has to move the answer, or compressing would be a way to hide from the killer
  // rather than a way to be smaller.
  smallSpace.compressedBytes_ = (kLarge - kSmall + 1) * kPageSize;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection ignored the store a process's compressed pages occupy");
  }

  // Put back before the processes are dropped, so that nothing reads counters that never described
  // any memory -- and so that a kill arriving in this window has nothing outlandish to rank.
  smallSpace.private_ = 0;
  smallSpace.compressedBytes_ = 0;
  largeSpace.private_ = 0;

  DbgPrintf("Victim selection ranks by what ending a process returns and passes over one exiting");
}

} // namespace desktop::kernel
#endif
