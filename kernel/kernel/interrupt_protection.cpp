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

void InterruptProtection::lower(Irql irql) {
  Irql previous = getIrql();
  if (irql > previous) {
    panic("Attempt to lower to an elevated interrupt protection level");
  }

  setIrql(irql);
}

Irql InterruptProtection::raise(Irql irql) {
  Irql previous = getIrql();
  if (irql < previous) {
    panic("Attempt to raise to a lower interrupt protection level");
  }

  setIrql(irql);
  return previous;
}

InterruptProtection::Region::Region(Irql irql) { previous_ = raise(irql); }

InterruptProtection::Region::~Region() { lower(); }

void InterruptProtection::Region::lower() { InterruptProtection::lower(previous_); }
} // namespace desktop::kernel
