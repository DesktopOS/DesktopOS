/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <stdint.h>

namespace desktop {

// What the machine has and what is left of it.
//
// A block rather than out parameters because the accounting has more to say as it grows, and a
// call whose arguments are its answer has to be renumbered to add a field.
struct SystemMemoryInfo {
  // Every page the page database describes, which is what the firmware called available less the
  // parts of it the kernel withheld at boot.
  uint64_t totalPages;

  // What the page allocator has this instant.
  //
  // A moment and not a promise. The system overcommits, so this is what is left rather than what is
  // unclaimed, and it can be lower a moment later without anything having gone wrong. It also
  // understates: a page parked in a processor's magazine is spent as far as this is concerned.
  uint64_t freePages;

  // What the two counts above are counting, so that a program reading them does not have to have
  // been told the page size separately.
  uint64_t pageSize;

  // How many pages the kernel holds behind its own address space: the slab allocator's growth,
  // every thread's kernel stack, every pageset's table of slots. Memory that is in use and that no
  // pressure can recover, so it is the part of the total that is never coming back.
  uint64_t kernelPages;

  // How many pages the file cache is holding, which is what the system can still take back without
  // asking anybody. An upper bound: a page a write has dirtied stays until the pager collects it,
  // and this does not tell those apart.
  uint64_t cachedPages;

  // How much room the machine has left, measured against free memory plus the cache. What a program
  // should do about each level is in the enumeration's own description.
  MemoryPressure pressure;

  // How many page faults have had to give the file cache back before they could be answered, since
  // boot. A machine that never wants for memory leaves this at zero; one that is working out of its
  // cache raises it steadily, which is the difference between comfortable and coping.
  uint64_t faultReclaims;
};

// What a processor running nothing reports as the process it is running. Every real identity is
// below it, the kernel being zero, so this cannot be mistaken for one.
inline constexpr uint64_t kIdleProcessor = ~uint64_t{0};

// How many processors one systemProcessorInfo call may be asked about. The entries are staged on
// the kernel stack, which is what bounds this; no machine here has anything like as many.
inline constexpr size_t kMaxProcessorInfoCount = 64;

// What one processor has done with the time since boot.
struct SystemProcessorInfo {
  // How the kernel numbers it, which is what the boot log names and what pcb() indexes by.
  uint32_t number;

  // Microseconds this processor spent in its idle thread. What is left of the machine's uptime is
  // what it did instead, so utilisation is a subtraction rather than a second counter.
  uint64_t idleMicroseconds;

  // The process whose thread it is running, or kIdleProcessor while it is idle. The kernel's own
  // threads report zero, which is the kernel's identity and is what they are.
  uint64_t runningProcessId;

  // When the quantum it is in began, on the clock upMicroseconds is measured on.
  //
  // What a reader needs in order to be right about a thread that is running now. Time is charged
  // when a thread gives a processor up, so a thread nothing has preempted has been charged nothing
  // at all -- which, for the one compute-bound program on an otherwise idle machine, is every
  // microsecond it has ever used. Adding `upMicroseconds - quantumStart` to whatever
  // runningProcessId names is the correction.
  //
  // This and runningProcessId are read one after the other rather than together, so a reader can
  // pair a new identity with an old start. The error that costs is bounded by one quantum, and
  // what is being measured is a statistic; taking the two atomically would mean a lock on the
  // switch path to answer a question nothing is waiting on.
  uint64_t quantumStart;
};
} // namespace desktop

namespace desktop::base {

// Reads what the machine has and what is left of it.
//
// Unprivileged, deliberately. How much memory a machine has is not a secret, and a program sizing
// itself against the machine it is running on has no other way to ask.
SystemCall SystemCallError systemMemoryInfo(desktop::SystemMemoryInfo *info);

// Hands back a handle to the memory pressure level, which objectWaitAsync can then be told to
// report on.
//
// Every caller is given a handle to the same object, because there is one machine and one answer.
// What arrives when it fires is that the level has moved and not what it moved to: read that with
// systemMemoryInfo, so that a watcher woken late sees what is true when it looks rather than a
// queue of what used to be.
//
// Unprivileged, for the reason systemMemoryInfo is. A program that would give memory back if it
// were asked should not have to be granted a right to be asked.
SystemCall SystemCallError systemPressureObject(desktop::PressureHandle *pressure);

// The processors, what each has done with the time since boot, and how long that is.
//
// `reported` receives how many entries were written, which is how many processors there are when
// `count` was at least that; a smaller `count` fills what it can and is not an error. The uptime
// comes back beside them because every ratio a caller works out is taken against it, and reading it
// separately would be reading it at a different moment from the counters.
//
// Unprivileged, for the reason systemMemoryInfo is.
SystemCall SystemCallError systemProcessorInfo(desktop::SystemProcessorInfo *entries, size_t count,
                                               uint64_t *upMicroseconds, size_t *reported);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
