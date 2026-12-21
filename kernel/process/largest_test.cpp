/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Checks which process an out-of-memory kill would choose.
//
// Done here rather than in the test suite because testing Process::largest() from user space means
// exhausting memory, which makes every service's allocations fail at once. This checks that the
// ranking prefers the lowest band and then the process that would free the most, and skips the
// ones it must.
//
// The counters are written directly rather than by mapping memory, so the sizes are the test's own.
// These processes have no threads, so leaving them at sizes no real process could have is safe.
void processLargestSelfTest() {
  // Page counts no real process could reach, so largest() picks one of these. They are written
  // straight into the counters and describe no memory, so large values are safe.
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

  // An exiting process is skipped: its memory is already being returned, and ending it again frees
  // nothing while the faulting process stays short. Set by state here rather than by racing a real
  // teardown.
  large->state_ = Process::State::kExiting;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection did not pass over a process that was already exiting");
  }

  large->state_ = Process::State::kRunning;

  // So is an essential one, whatever it holds: the machine cannot run on without it.
  large->setEssential(true);
  if (Process::largest().get() != small.get()) {
    panic("Victim selection did not pass over an essential process");
  }

  large->setEssential(false);

  // Compressed memory counts as the space it occupies. Enough compressed data to put the small
  // process ahead of the large one must change the answer, or compression would hide a process from
  // the killer.
  smallSpace.compressedBytes_ = (kLarge - kSmall + 1) * kPageSize;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection ignored the store a process's compressed pages occupy");
  }

  smallSpace.compressedBytes_ = 0;

  // Pagesets charged to a process count too, or memory kept in a pageset would be invisible here.
  smallSpace.account()->pagesetPages_ = kLarge - kSmall + 1;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection ignored the pagesets charged to a process");
  }

  smallSpace.account()->pagesetPages_ = 0;

  // So does the kernel memory held on its behalf, which ending it also returns.
  smallSpace.account()->kernelBytes_ = (kLarge - kSmall + 1) * kPageSize;
  if (Process::largest().get() != small.get()) {
    panic("Victim selection ignored the kernel memory charged to a process");
  }

  smallSpace.account()->kernelBytes_ = 0;

  // A band comes before size: the process a person is using is ended last, and one they have not
  // looked at for a while first, whatever each holds. The machine's other processes have no band
  // yet, which ranks between kBackground and kVisible, and hold far less than these.
  largeSpace.setBand(ProcessBandSource::kWindows, ProcessBand::kFocused);
  if (Process::largest().get() != small.get()) {
    panic("Victim selection did not pass over the focused process for one with no band");
  }

  smallSpace.setBand(ProcessBandSource::kWindows, ProcessBand::kLongHidden);
  largeSpace.setBand(ProcessBandSource::kWindows, ProcessBand::kBackground);
  if (Process::largest().get() != small.get()) {
    panic("Victim selection did not choose the long hidden process first");
  }

  // The highest band any source gives is the one that counts: with another source's band the
  // small process is in the background too, and the larger of the two goes first.
  smallSpace.setBand(ProcessBandSource::kSound, ProcessBand::kBackground);
  if (Process::largest().get() != large.get()) {
    panic("Victim selection did not rank by the highest band a process was given");
  }

  smallSpace.setBand(ProcessBandSource::kWindows, ProcessBand::kNone);
  smallSpace.setBand(ProcessBandSource::kSound, ProcessBand::kNone);
  largeSpace.setBand(ProcessBandSource::kWindows, ProcessBand::kNone);

  // Reset before the processes are dropped, so nothing reads counters that never described memory,
  // and a real kill in this window does not rank these.
  smallSpace.private_ = 0;
  largeSpace.private_ = 0;

  DbgPrintf(
      "Victim selection ranks by band, then by what ending a process returns, and passes over "
      "one exiting or essential");
}

} // namespace desktop::kernel
#endif
