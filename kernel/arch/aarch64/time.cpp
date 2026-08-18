/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/kernel.h>
#include <kernel/processor.h>

// The ARM generic timer, which is a good deal less work than the x86-64 counterpart: CNTFRQ_EL0
// states the frequency rather than leaving it to be calibrated against another clock, CNTPCT_EL0 is
// the monotonic count, and CNTV_TVAL_EL0 with CNTV_CTL_EL0 arms a one-shot. None of it is written
// yet, because a timer with nothing to deliver its interrupt through is not much of a timer -- the
// GIC comes first.

namespace desktop::kernel {

void sleep(uint64_t minTime, uint64_t maxTime) {
  panic("Timekeeping is not implemented on aarch64");
}
} // namespace desktop::kernel
