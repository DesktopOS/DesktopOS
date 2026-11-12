/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's clock adjustment interface
 *   toybox port
 **********************************************************/
#pragma once

// sntp includes this for `sntp -a`, which slews the clock through adjtimex(). The real-time clock
// here is the monotonic one plus an offset that clockSet replaces, and nothing slews it
// (kernel/time.md), so ports/toybox/compat.c's adjtimex() fails with ENOSYS, which sntp reports.
// Only what sntp names is declared.
struct timex {
  unsigned modes;
  long offset;
};

#define ADJ_OFFSET_SINGLESHOT 0x8001

int adjtimex(struct timex *__buf);
