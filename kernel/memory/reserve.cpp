/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory reserve
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/process.h>

namespace desktop::kernel {
namespace {

// The thread a region belongs to, or none when there is not yet one to ask. currentThread() reads a
// per-processor register, and PageMagazinesEnabled is what says that register has been programmed
// -- see its declaration. Everything allocating before then is boot, on the only processor there
// is, with nothing running that the reserve would be kept for.
Thread *reservingThread() { return PageMagazinesEnabled ? currentThread() : nullptr; }
} // namespace

MemoryReserve::Region::Region() {
  if (auto thread = reservingThread()) {
    thread->enterMemoryReserve();
  }
}

// The same thread that opened it: a region is a local of the thread it belongs to, and a thread
// stays itself across a preemption.
MemoryReserve::Region::~Region() {
  if (auto thread = reservingThread()) {
    thread->leaveMemoryReserve();
  }
}

bool MemoryReserve::available() {
  auto thread = reservingThread();
  return !thread || thread->holdingMemoryReserve();
}

#ifdef DBG
// Whether a region says what it means for as long as it exists and no longer. The mechanism has one
// quiet failure -- a count that does not come back to zero -- and it is quiet in both directions: a
// region left open hands the reserve to everything that thread does afterwards, and one closed
// twice takes it away from the teardown that is still inside it. Neither shows up as a failure
// anywhere near where it was caused.
void memoryReserveSelfTest() {
  if (MemoryReserve::available()) {
    panic("The memory reserve was available outside a region");
  }

  {
    MemoryReserve::Region outer;
    if (!MemoryReserve::available()) {
      panic("The memory reserve was not available inside a region");
    }

    {
      MemoryReserve::Region inner;
      if (!MemoryReserve::available()) {
        panic("The memory reserve was not available inside a nested region");
      }
    }

    if (!MemoryReserve::available()) {
      panic("The memory reserve was given up by a nested region rather than by the one holding it");
    }
  }

  if (MemoryReserve::available()) {
    panic("The memory reserve was still available after its region");
  }

  DbgPrintf("Memory reserve self test passed");
}
#endif
} // namespace desktop::kernel
