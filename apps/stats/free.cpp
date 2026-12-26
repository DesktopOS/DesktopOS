/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   free
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>

// Shows total and remaining memory.
//
// The cache has its own column rather than counting as used, since the machine can reclaim it on
// demand, and counting it as used makes a healthy machine look out of memory. The arithmetic is in
// text::summarise so this and sysctl cannot disagree.
int main(int, char *[], char *[]) {
  desktop::stats::Memory memory;
  if (!desktop::stats::readMemory(memory)) {
    fprintf(stderr, "free: could not read memory statistics.\n");
    return 1;
  }

  using desktop::stats::text::formatBytes;
  auto summary = desktop::stats::text::summarise(memory);

  // Lazily freed memory is what programs gave back and the system has not yet taken, which it does
  // before anything else, so it is apart from used, as the cache is.
  printf("%-10s %10s %10s %10s %10s %10s\n", "", "total", "used", "free", "cached", "lazy");
  printf("%-10s %10s %10s %10s %10s %10s\n", "memory:", formatBytes(summary.totalBytes).c_str(),
         formatBytes(summary.usedBytes).c_str(), formatBytes(summary.freeBytes).c_str(),
         formatBytes(summary.cachedBytes).c_str(), formatBytes(summary.lazyBytes).c_str());

  // What the kernel holds, and what for. Both it and the boot reservation are part of used; they
  // are what used contains besides what processes are charged for.
  printf("\n%-10s %10s\n", "kernel:", formatBytes(summary.kernelBytes).c_str());
  printf("%-10s %10s  %s allocated\n", "  heap:", formatBytes(summary.heapBytes).c_str(),
         formatBytes(summary.heapInUseBytes).c_str());
  printf("%-10s %10s\n", "  stacks:", formatBytes(summary.stackBytes).c_str());
  printf("%-10s %10s\n", "  tables:", formatBytes(summary.tableBytes).c_str());
  printf("%-10s %10s\n", "  devices:", formatBytes(summary.deviceBytes).c_str());
  printf("%-10s %10s\n", "reserved:", formatBytes(summary.reservedBytes).c_str());

  // The part of the cache the machine cannot take back until it is written. Printed only when there
  // is any.
  if (summary.dirtyBytes) {
    printf("%-10s %10s\n", "dirty:", formatBytes(summary.dirtyBytes).c_str());
  }

  // Compressed memory and its cost, meaningful only together. Printed only when nonzero, so a
  // machine that has never been short shows nothing about compression.
  if (summary.compressedBytes) {
    printf("%-10s %10s in %s\n", "packed:", formatBytes(summary.compressedBytes).c_str(),
           formatBytes(summary.storeBytes).c_str());
  }

  printf("%-10s %10s\n", "pressure:", desktop::stats::text::pressureName(memory.pressure));

  // Faults that had to reclaim cache before completing. Zero on a machine that never runs short,
  // and rising steadily on one running out of its cache.
  printf("%-10s %10llu\n", "reclaims:", static_cast<unsigned long long>(memory.faultReclaims));
  return 0;
}
