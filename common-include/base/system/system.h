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

  // How many pages the system is holding compressed rather than as memory, and how many pages of
  // memory it is holding them in. Anonymous memory that could not be dropped because nothing could
  // fetch it again, kept at a fraction of its size instead. The ratio between the two is what says
  // whether that is paying for itself; see kernel/memory/compression.md.
  uint64_t compressedPages;
  uint64_t storePages;

  // How many pages have been expanded back out of the store since boot. The counterpart of
  // faultReclaims below: a machine that compresses and never expands is one whose sweep is picking
  // pages nothing wanted, which is the outcome this is for; one that expands as fast as it
  // compresses is paying for the same pages twice.
  uint64_t decompressions;

  // How much room the machine has left, measured against free memory plus the cache. What a program
  // should do about each level is in the enumeration's own description.
  MemoryPressure pressure;

  // How many page faults have had to give the file cache back before they could be answered, since
  // boot. A machine that never wants for memory leaves this at zero; one that is working out of its
  // cache raises it steadily, which is the difference between comfortable and coping.
  uint64_t faultReclaims;
};

// How many orders the page allocator has: one page at index zero, doubling, so the largest block it
// will ever hand out is 2^(kAllocatorOrderCount - 1) pages. And the same for the kernel's own pool,
// which is a buddy allocator over its address space rather than over physical memory.
inline constexpr unsigned kAllocatorOrderCount = 11;
inline constexpr unsigned kPoolOrderCount = 19;

// How many regions one systemRegionInfo call may be asked for, which is the bound the entries are
// staged against on the kernel stack.
inline constexpr size_t kMaxRegionInfoCount = 16;

// One region of physical memory, as the page allocator holds it.
struct SystemRegionInfo {
  uint64_t base;
  uint64_t pages;
  uint64_t freePages;

  // Pages inside this region that were never the allocator's: what firmware claimed, and the page
  // database's own metadata.
  uint64_t reservedPages;

  // How many free blocks there are of each order, index zero being one page.
  //
  // **This is what tells a machine that is short of memory from one that is merely fragmented.** A
  // third of the pages free with nothing above order two is a machine whose next large allocation
  // fails, and the free page count alone says nothing about it. The allocator has always kept these
  // counts; only the printing of them was ever conditional on a debug build.
  uint32_t freeBlocks[kAllocatorOrderCount];
};

// The kernel's own address space allocator.
struct SystemPoolInfo {
  uint64_t base;
  uint64_t pages;
  uint64_t freePages;
  uint32_t freeBlocks[kPoolOrderCount];

  // Pages parked in the processors' magazines: taken from the page allocator and not handed out.
  //
  // Reported so that the difference between the sum of the regions' free pages and what
  // systemMemoryInfo says is explicable rather than nearly right. It is a property of the physical
  // allocator rather than of the pool, and it is here because it is the other thing a caller adding
  // up memory has to know about.
  //
  // The kernel heap's per-processor magazines need no such figure. They cache objects inside slabs
  // whose pages are committed either way, so a parked object moves no page count at all.
  uint64_t magazinePages;
};

// What the machine is being asked to do with its power. See systemPower.
enum class SystemPowerAction : uint32_t {
  kOff = 0,
  kReset = 1,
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
  //
  // Never greater than the uptime reported alongside it, so that subtraction cannot underflow.
  uint64_t idleMicroseconds;

  // The process whose thread it is running, or kIdleProcessor while it is idle. The kernel's own
  // threads report zero, which is the kernel's identity and is what they are.
  uint64_t runningProcessId;

  // Start of the running quantum on the upMicroseconds clock. Add elapsed time to
  // runningProcessId's charged CPU time. These fields are sampled separately, so the
  // identity and start time may come from different scheduling states.
  //
  // Never later than the uptime reported alongside it: `upMicroseconds - quantumStart` is the
  // elapsed time and cannot underflow. A quantum that began during the call, or one timed by a
  // processor whose clock runs a little ahead of the one that read the uptime, is reported as
  // having begun at the uptime, so the elapsed time is zero rather than enormous.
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
// separately would be reading it at a different moment from the counters. It is read after them and
// is never earlier than any figure reported with it, so a caller's subtractions cannot underflow.
//
// Unprivileged, for the reason systemMemoryInfo is.
SystemCall SystemCallError systemProcessorInfo(desktop::SystemProcessorInfo *entries, size_t count,
                                               uint64_t *upMicroseconds, size_t *reported);

// The regions of physical memory and what is free in each. `reported` receives how many were
// written; a `count` smaller than the machine has fills what it can and is not an error.
//
// Unprivileged, for the reason systemMemoryInfo is.
SystemCall SystemCallError systemRegionInfo(desktop::SystemRegionInfo *entries, size_t count,
                                            size_t *reported);

// And the kernel's own pool. One answer rather than a list: there is one pool.
SystemCall SystemCallError systemPoolInfo(desktop::SystemPoolInfo *info);

// What the boot loader was told to hand this kernel, which is how somebody who is not the author
// decides -- at the moment of booting, without rebuilding -- how much this system says and what it
// measures. See library/commandline.md for the words it takes and who reads them.
//
// `buffer` receives as much of the line as `capacity` allows and is always terminated. `length`
// receives how long the line is without its terminator, so a caller whose buffer was too small
// knows it and can ask again; a `capacity` of zero asks only for that, and `buffer` may be null.
//
// Unprivileged, for the reason systemMemoryInfo is: what this machine was booted with is not a
// secret from the programs running on it.
SystemCall SystemCallError systemCommandLine(char *buffer, size_t capacity, size_t *length);

// Tells the kernel to behave as though `pages` more were gone than are, and says through
// `previous` what it was pretending before. Zero stops it pretending.
//
// The reclaim sweep and the pressure level both decide from one number -- free pages, plus the
// cache for the level -- and this is subtracted from it. Compression, reclamation and the level
// itself then run as they would against a real shortage, while every page remains there for
// whoever asks: no allocation anywhere is refused because of this.
//
// It exists so that a test can exercise those paths without taking the machine's memory away from
// the services running on it. Doing that for real refuses allocations in every process at once,
// across code that is not all hardened for it, which is a cascade rather than a test.
//
// Test builds only. A production kernel answers kNoCall, which is what a caller should expect and
// is why the call is declared either way rather than moving the numbers of the calls after it.
SystemCall SystemCallError systemSimulateShortage(uint64_t pages, uint64_t *previous);

// Stops or restarts the machine, now, without asking anything else first.
//
// The whole of what a kernel can do about power: the registers and the firmware calls that need no
// interpreter. It does not return when it works.
//
// kAccess is a handle without SystemRights::kPowerOff, kInvalid an action this does not define, and
// kNoCall a machine this kernel has no way to ask -- turning a PC off needs \_S5_ out of the DSDT,
// which means the AML interpreter, which is the Acpi service's. See services/acpi/acpi.md.
//
// Nothing here ends a program, flushes a volume or warns anybody. That ordering is the Power
// service's and this is its last step; see services/power.md.
SystemCall SystemCallError systemPower(SystemHandle system, desktop::SystemPowerAction action);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
