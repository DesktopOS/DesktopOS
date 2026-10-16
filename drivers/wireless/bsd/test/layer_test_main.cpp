/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   OpenBSD compatibility layer: its checks
 *   Desktop Drivers
 **********************************************************/
#include "bsd.h"
#include "layer_test.h"
#include <cstdio>
#if __has_include(<base/process.h>)
// Declares main with C linkage, which the system's freestanding compile does not assume.
#include <base/process.h>
#endif

// The same program natively, as a build test, and in the system, where the suite runs it. Failures
// are logged through the layer as they happen; this reports the total.
int main(int, char *[], char *[]) {
  if (bsd_init() != 0) {
    std::fprintf(stderr, "The OpenBSD layer did not start.\n");
    return 1;
  }
  auto failures = bsd_layer_test();
  if (failures != 0) {
    std::fprintf(stderr, "%d OpenBSD layer check(s) failed.\n", failures);
    return 1;
  }
  std::printf("The OpenBSD layer passed.\n");
  return 0;
}
