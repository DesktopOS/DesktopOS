/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   InterruptProtection class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// Zeroed, so it reads as kNormal with nothing deferred, and as no current thread or process.
alignas(ProcessorControlBlock) uint8_t EarlyControlBlock[sizeof(ProcessorControlBlock)];

// Checked after the change rather than before, which saves a read of the level on every lock taken
// and released; a wrong direction ends in a panic either way.
void InterruptProtection::lower(Irql irql) {
  if (swapIrql(irql) < irql) {
    panic("Attempt to lower to an elevated interrupt protection level");
  }
}

Irql InterruptProtection::raise(Irql irql) {
  auto previous = swapIrql(irql);
  if (irql < previous) {
    panic("Attempt to raise to a lower interrupt protection level");
  }
  return previous;
}

InterruptProtection::Region::Region(Irql irql) { previous_ = raise(irql); }

InterruptProtection::Region::~Region() { lower(); }

void InterruptProtection::Region::lower() { InterruptProtection::lower(previous_); }
} // namespace desktop::kernel
