/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory reserve
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/process.h>

namespace desktop::kernel {
namespace {

// The thread a region belongs to, or none before there is one. currentThread() reads a
// per-processor register, and PageMagazinesEnabled indicates it has been programmed (see its
// declaration). Everything allocating before then is single-processor boot, with nothing for the
// reserve to protect.
Thread *reservingThread() { return PageMagazinesEnabled ? currentThread() : nullptr; }
} // namespace

MemoryReserve::Region::Region() {
  if (auto thread = reservingThread()) {
    thread->enterMemoryReserve();
  }
}

// Closed by the thread that opened it: a region is local to its thread, and a thread stays the same
// thread across preemption.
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
// Checks that a region grants the reserve exactly while it exists. The mechanism has one silent
// failure mode, an unbalanced count, and it is silent both ways: a region left open gives the
// reserve to everything the thread does afterwards, and one closed twice takes it from a teardown
// still inside it. Neither fails anywhere near its cause.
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
