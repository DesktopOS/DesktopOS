/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The simulated medium's checks
 *   Desktop Drivers
 **********************************************************/
#include "../bsd/bsd.h"
#include "sim_test.h"
#include <cstdio>

// On the build machine only: the system runs the same sequence through the driver, as the suite's
// useWireless.
int main() {
  if (bsd_init() != 0) {
    std::fprintf(stderr, "The OpenBSD layer did not start.\n");
    return 1;
  }
  auto failures = sim_test();
  if (failures != 0) {
    std::fprintf(stderr, "%d simulated medium check(s) failed.\n", failures);
    return 1;
  }
  std::printf("The simulated medium passed.\n");
  return 0;
}
