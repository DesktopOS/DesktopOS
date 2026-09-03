/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Giving the file cache back
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <atomic>
#include <kernel/pageset.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <vector>

// What memory the system can have back, and when it takes it.
//
// The only memory that can be given back is the file cache: a page a pager filled can be asked for
// again, which is the whole of what makes dropping it safe. Anonymous memory has nowhere to come
// from a second time -- that is what swap would be, and there is none -- and a fixed pageset's
// pages were never the kernel's. See services/files.md.
namespace desktop::kernel {

// Declared here rather than in a header: the list they work on is pageset.cpp's, and nothing but
// this file has any business reaching it.
size_t reclaimableCopy(std::vector<PagesetRef> &into);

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

// How many faults have had to give the file cache back before they could be answered.
//
// Kept because it is the only way to see that path run. A fault that reclaims and carries on looks
// exactly like one that never wanted for memory, and the sweep below would have freed the same
// pages a quarter second later -- so without a count there is nothing to tell a system whose faults
// are rescuing themselves from one that is comfortable.
std::atomic<uint64_t> FaultReclaims;

int reclaimThread(void *) {
  for (;;) {
    sleep(kSweepInterval);

    auto free = freePageCount();
    if (free >= LowWater) {
      continue;
    }

    auto wanted = static_cast<size_t>(LowWater - free);
    auto freed = reclaimPages(wanted);
    if (freed) {
      DbgPrintf("Reclaimed %llu page(s) of the file cache; %llu were free against a mark of %llu",
                static_cast<unsigned long long>(freed), static_cast<unsigned long long>(free),
                static_cast<unsigned long long>(LowWater));
    }
  }
}
} // namespace

void countFaultReclaim() { FaultReclaims.fetch_add(1, std::memory_order_relaxed); }

uint64_t faultReclaimCount() { return FaultReclaims.load(std::memory_order_relaxed); }

size_t reclaimPages(size_t wanted) {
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

    freed += pageset->reclaimSome(wanted - freed);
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
