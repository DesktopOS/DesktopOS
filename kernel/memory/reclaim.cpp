/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Giving the file cache back
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <atomic>
#include <kernel/address_space.h>
#include <kernel/compress.h>
#include <kernel/pageset.h>
#include <kernel/pressure.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/trace.h>
#include <vector>

// Background pressure handling tries compression, then the reclaimable pageset list.
// Fault-time allocation failure tries reclamation, then process termination.
// Fixed physical pagesets are excluded. See memory.md and compression.md.
namespace desktop::kernel {

// Declared here rather than in a header: the list they work on is pageset.cpp's, and nothing but
// this file has any business reaching it.
size_t reclaimableCopy(std::vector<PagesetRef> &into);
void reclaimableRotate(Pageset &pageset);
size_t compressibleCopy(std::vector<PagesetRef> &into);
void compressibleRotate(Pageset &pageset);

namespace {

// How often the sweep looks, and how far below which it acts.
//
// It looks rather than being told, which is the honest version of a watermark for now: telling it
// means signalling from inside the allocator, and the allocator is reached from under the innermost
// lock a page fault takes. A wakeup every quarter second that finds nothing to do costs less than
// getting that wrong.
constexpr uint64_t kSweepInterval = 250000;

// A sixteenth of what the machine started with, which on the boards this runs on is a few thousand
// pages: enough that the sweep has time to work before an allocation fails, and little enough that
// a system with memory to spare never pays for the cache being large.
constexpr uint64_t kLowWaterFraction = 16;

// The mark itself, in pages. What one sweep asks for is the whole of the shortfall below it: the
// cache is given back only as far as the mark, so a system that is barely under pays barely
// anything, and there is no second policy hiding in how much of the gap to close.
uint64_t LowWater = 0;

// Which process the next sweep of anonymous memory starts after.
//
// No lock: the sweep is one thread and nothing else reads or writes this. A process that went away
// between two sweeps leaves an identity nothing matches, which nextRunning answers by giving back
// whatever is above it -- the cursor names a position in an ordering and not a process.
uint64_t CompressCursor = 0;

// How many faults have had to give the file cache back before they could be answered.
//
// Kept because it is the only way to see that path run. A fault that reclaims and carries on looks
// exactly like one that never wanted for memory, and the sweep below would have freed the same
// pages a quarter second later -- so without a count there is nothing to tell a system whose faults
// are rescuing themselves from one that is comfortable.
std::atomic<uint64_t> FaultReclaims;

// Where the levels sit, as a divisor of the memory the machine has.
//
// Two thresholds each rather than one, because a level that is decided by a single number flaps: a
// machine sitting exactly on the mark would announce a change every time the sweep looked, and a
// program that answers by giving memory back would be told to do it again the moment it had. So a
// level is entered at one point and left at a looser one, and the gap between them is what a
// program's answer has room to land in.
constexpr uint64_t kWarningEnter = 8;
constexpr uint64_t kWarningLeave = 6;
constexpr uint64_t kCriticalEnter = 32;
constexpr uint64_t kCriticalLeave = 16;

// How long a fault waits for the process it ended to actually be gone. Long enough for the reaper
// to run, which is a scheduling decision and not a piece of work; short enough that a victim wedged
// somewhere does not hold the faulter for ever, and the fault fails the way it used to instead.
constexpr int64_t kKillTimeout = 2000000;

std::atomic<MemoryPressure> Level = MemoryPressure::kNormal;

// How many pages to pretend are gone. See setSimulatedShortage in memory.h for what it is for.
//
// Subtracted wherever a shortage is decided and nowhere else, so that it moves the level and drives
// the sweep without a single allocation being refused. Zero on a machine nobody is testing, which
// is every production machine: nothing sets this but the system call, and that call is not built
// into a production kernel.
std::atomic<uint64_t> SimulatedShortage;

// Free pages as the reclaimer is to believe them, which is the real count less what is being
// pretended away, floored at zero.
uint64_t shortOf(uint64_t pages) {
  auto pretended = SimulatedShortage.load(std::memory_order_relaxed);
  return (pages > pretended) ? (pages - pretended) : 0;
}

const char *pressureName(MemoryPressure level) {
  switch (level) {
  case MemoryPressure::kWarning:
    return "warning";

  case MemoryPressure::kCritical:
    return "critical";

  default:
    return "normal";
  }
}

// What the level would be, given where it already is.
//
// Free memory plus the cache, because the cache is memory the system can have back and a machine
// whose memory is all cache is not short of any. It is an upper bound -- a dirty page is counted
// and cannot be recovered until the pager collects it -- which is the same direction
// cachedPageCount is wrong in and is why the thresholds are as early as they are. Rising is
// immediate and falling has to clear the looser mark of the level being left, but a level that
// clears both marks at once falls all the way. Memory comes back in the lump a program gives it
// back in, and stepping down a level at a time would report a machine as short a quarter of a
// second after it had stopped being short, and tell every watcher twice.
MemoryPressure levelFor(MemoryPressure current, uint64_t available, uint64_t total) {
  if (available < total / kCriticalEnter) {
    return MemoryPressure::kCritical;
  }

  if ((current == MemoryPressure::kCritical) && (available <= total / kCriticalLeave)) {
    return MemoryPressure::kCritical;
  }

  if (available < total / kWarningEnter) {
    return MemoryPressure::kWarning;
  }

  if ((current != MemoryPressure::kNormal) && (available <= total / kWarningLeave)) {
    return MemoryPressure::kWarning;
  }

  return MemoryPressure::kNormal;
}

// Moves the level if it has changed, and says so once rather than at every look.
//
// Called from the sweep and from a fault that had to reclaim, both of which hold nothing -- which
// is what lets this read three counts and write one without ordering itself against anything.
void evaluatePressure() {
  auto total = totalPageCount();
  if (!total) {
    return;
  }

  auto available = shortOf(freePageCount() + cachedPageCount());
  auto current = Level.load(std::memory_order_relaxed);
  auto next = levelFor(current, available, total);
  if (next == current) {
    return;
  }

  // Whoever wins the exchange is the one that reports it. A loser has been overtaken by a level
  // worked out later, which is the one worth having.
  if (Level.compare_exchange_strong(current, next, std::memory_order_relaxed)) {
    DbgPrintf("Memory pressure is %s: %llu of %llu page(s) available", pressureName(next),
              static_cast<unsigned long long>(available), static_cast<unsigned long long>(total));

    // Told after the level is written, so that a watcher woken by this reads the level that woke it
    // rather than the one before.
    Pressure::moved();
  }
}

int reclaimThread(void *) {
#ifdef DBG
  memoryReserveSelfTest();

  // Here because this is the thread that would use the answer, and early because it wants to be the
  // largest thing on the machine while it asks.
  processLargestSelfTest();
#endif

  for (;;) {
    sleep(kSweepInterval);

    evaluatePressure();

    // Counters rather than a span, because what they answer is "how is this trending" and not "how
    // long did that take". Emitted every sweep so that two runs compare, which is what --mode
    // compare needs of them.
    traceCounter(TraceCategory::kCompress, "compressedPages", compressedPageCount());
    traceCounter(TraceCategory::kCompress, "storePages", compressedStorePages());

    auto free = shortOf(freePageCount());
    if (free >= LowWater) {
      continue;
    }

    auto wanted = static_cast<size_t>(LowWater - free);

    // Compression before the cache, and what is left of the shortfall is what the cache is asked
    // for. A sweep that compressed everything it could and still came up short is one the cache
    // then answers, so the two rungs share one number rather than each having a policy about how
    // much of the gap to close.
    size_t shared = 0;
    auto squeezed = compressPages(wanted, shared);
    auto freed = reclaimPages(wanted - squeezed);
    if (squeezed || freed) {
      DbgPrintf("Compressed %llu page(s) of anonymous memory and %llu of pagesets, and reclaimed "
                "%llu of the file cache; %llu were free against a mark of %llu",
                static_cast<unsigned long long>(squeezed - shared),
                static_cast<unsigned long long>(shared), static_cast<unsigned long long>(freed),
                static_cast<unsigned long long>(free), static_cast<unsigned long long>(LowWater));
    }
  }
}
} // namespace

void countFaultReclaim() {
  FaultReclaims.fetch_add(1, std::memory_order_relaxed);

  // A fault that had to reclaim is the earliest and least ambiguous evidence there is that the
  // machine is short, and it arrives with no lock held. Waiting for the sweep to notice would mean
  // announcing a quarter of a second after the fact, which for a burst is after it is over.
  evaluatePressure();
}

uint64_t faultReclaimCount() { return FaultReclaims.load(std::memory_order_relaxed); }

uint64_t setSimulatedShortage(uint64_t pages) {
  auto previous = SimulatedShortage.exchange(pages, std::memory_order_relaxed);

  // Told rather than waited for. The sweep looks every 250 ms and would find this on its own, but a
  // caller that has just asked for a shortage is about to wait for the level to move, and the wait
  // it writes should be for the level and not for the tick.
  evaluatePressure();
  return previous;
}

MemoryPressure memoryPressure() { return Level.load(std::memory_order_relaxed); }

bool endOverLimitProcess() {
  // The same reserve killLargestProcess opens, and for the same reason: this is reached from a
  // fault, the teardown below allocates, and an allocation that fails inside a destructor has
  // nothing between it and std::terminate. See the reserve in memory.md.
  MemoryReserve::Region reserve;

  auto process = currentProcess();

  // Already ending, and the fault it is taking on the way to its trap return is not a reason to end
  // it again -- nor to refuse, which is what a false here spares it. exit() on a process in that
  // state is harmless but the line below is not: it would say the same thing once per fault for as
  // long as the unwind took.
  if (process->getState() != Process::State::kRunning) {
    return false;
  }

  auto &space = process->addressSpace();
  DbgPrintf("Over its limit: ending process %u (%s), which holds %llu page(s) of its own against a "
            "limit of %llu",
            process->getId(), process->getImageName().c_str(),
            static_cast<unsigned long long>(space.privatePages() + space.compressedPages()),
            static_cast<unsigned long long>(space.pageLimit()));

  // Nothing waits for this one. It is the faulting process itself, which cannot wait for itself to
  // finish dying: the fault fails, the handler ends the thread, and the reaper does the rest.
  process->exit(-1);
  return true;
}

bool killLargestProcess() {
  // Ending a process needs memory: the snapshot Process::exit takes, the blocks of the wait below,
  // and every destructor the teardown runs. This is reached only from a fault that has already been
  // refused the memory it wanted, so none of it would succeed without the reserve.
  MemoryReserve::Region reserve;

  // A process that is already ending has no use for memory another process would give up: it is
  // running to its trap return, and will not be here to spend it. Its threads do fault on the way
  // out -- the victim of the last kill faults on its own code page as often as not -- and each of
  // those faults reaches here, where largest() skips the victim itself because it is no longer
  // running and picks whatever is next. That is how a kill ends a service: not because the policy
  // chose one over the runaway, but because the runaway's own dying fault asked for a second kill
  // nobody needed.
  if (currentProcess()->getState() != Process::State::kRunning) {
    return false;
  }

  auto victim = Process::largest();
  if (!victim) {
    return false;
  }

  auto held = victim->addressSpace().privatePages();
  DbgPrintf("Out of memory: ending process %u (%s), which holds %llu page(s) of its own",
            victim->getId(), victim->getImageName().c_str(), static_cast<unsigned long long>(held));

  victim->exit(-1);

  // The one that faulted, which cannot wait for itself to finish dying. Its caller rethrows and the
  // fault handler does the rest, which is the same end by a shorter road.
  if (victim.get() == currentProcess()) {
    return false;
  }

  // Asking is not enough. exit() only tells the threads to unwind; the pages come back when the
  // reaper has torn the address space down, and a caller that retried before then would find the
  // machine exactly as short as it was. A bound rather than a plain wait, so that a victim that
  // cannot finish does not take the faulter with it.
  victim->wait(kKillTimeout);
  return true;
}

size_t compressPages(size_t wanted, size_t &fromPagesets) {
  if (!wanted) {
    return 0;
  }

  // Keep headroom for allocating compression-store pages and restoring compressed pages.
  // Severe shortages must use reclamation or process termination.
  if (shortOf(freePageCount()) < (LowWater / 2)) {
    return 0;
  }

  size_t freed = 0;

  // Compress private address-space pages before shared pagesets. Advance a cursor
  // through processes for fairness, and bound each sweep even when nothing compresses.
  constexpr size_t kSweptProcesses = 8;

  for (size_t looked = 0; (looked < kSweptProcesses) && (freed < wanted); ++looked) {
    uint64_t next = 0;
    auto space = Process::nextRunningSpace(CompressCursor, next);
    if (!space) {
      // Round again from the start, once. A cursor past the last process would otherwise sweep
      // nothing for ever.
      if (!CompressCursor) {
        break;
      }

      CompressCursor = 0;
      continue;
    }

    CompressCursor = next;
    freed += space->compressSome(wanted - freed);
  }

  // Then the pagesets. Copied out and let go of, for the reason reclaimPages does it: compressSome
  // reaches address spaces to take the right to write away, and the list's lock must not be held
  // while it does.
  std::vector<PagesetRef> anonymous;
  compressibleCopy(anonymous);

  auto before = freed;
  for (const auto &pageset : anonymous) {
    if (freed >= wanted) {
      break;
    }

    auto took = pageset->compressSome(wanted - freed);
    if (!took) {
      continue;
    }

    freed += took;
    compressibleRotate(*pageset);
  }

  fromPagesets = freed - before;
  return freed;
}

size_t reclaimPages(size_t wanted) {
  // The rung below the kill, and short of memory for the same reason: the vector this needs is one
  // allocation between the machine and a sweep that would have freed thousands of pages.
  MemoryReserve::Region reserve;

  // Copied out and let go of, because reclaimSome reaches address spaces and the list's lock must
  // not be held while it does. Sized outside the lock and filled inside it, there being no
  // allocating under a spinlock.
  std::vector<PagesetRef> cached;
  reclaimableCopy(cached);

  size_t freed = 0;
  for (const auto &pageset : cached) {
    if (freed >= wanted) {
      break;
    }

    auto took = pageset->reclaimSome(wanted - freed);
    if (!took) {
      continue;
    }

    freed += took;

    // To the back, so the next sweep starts somewhere else. A sweep stops as soon as it has what it
    // asked for, so without this the front of the list would be the only part of the cache that was
    // ever given back.
    reclaimableRotate(*pageset);
  }

  return freed;
}

void createReclaimer() {
  LowWater = freePageCount() / kLowWaterFraction;

  auto sweep = Thread::create(reclaimThread);

  // Below everything that runs because somebody asked for something. Giving memory back is work the
  // system does when it is otherwise idle, and a sweep that preempted a fault would be taking the
  // time of the thread it is trying to help.
  sweep->setPriority(Thread::Priority::kLow);
  sweep->start();
}
} // namespace desktop::kernel
