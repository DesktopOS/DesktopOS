/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   free
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>

// What the machine has and what is left of it.
//
// The cache is a column of its own rather than part of "used", because the machine can have it back
// for the asking -- counting it as used is what makes people believe a healthy machine is out of
// memory. The arithmetic is text::summarise so that this and sysctl cannot disagree about it.
int main(int, char *[], char *[]) {
  desktop::stats::Memory memory;
  if (!desktop::stats::readMemory(memory)) {
    fprintf(stderr, "free: could not read the machine's memory.\n");
    return 1;
  }

  using desktop::stats::text::formatBytes;
  auto summary = desktop::stats::text::summarise(memory);

  printf("%-10s %10s %10s %10s %10s\n", "", "total", "used", "free", "cached");
  printf("%-10s %10s %10s %10s %10s\n", "memory:", formatBytes(summary.totalBytes).c_str(),
         formatBytes(summary.usedBytes).c_str(), formatBytes(summary.freeBytes).c_str(),
         formatBytes(summary.cachedBytes).c_str());

  printf("\n%-10s %10s\n", "kernel:", formatBytes(summary.kernelBytes).c_str());

  // What is held compressed and what holding it costs, which only mean anything together. Printed
  // only when there is some, so a machine that has never been short says nothing about a mechanism
  // it has never used.
  if (summary.compressedBytes) {
    printf("%-10s %10s in %s\n", "packed:", formatBytes(summary.compressedBytes).c_str(),
           formatBytes(summary.storeBytes).c_str());
  }

  printf("%-10s %10s\n", "pressure:", desktop::stats::text::pressureName(memory.pressure));

  // Faults that had to give the cache back before they could be answered. Zero on a machine that
  // never wants for memory, and rising steadily on one that is working out of its cache, which is
  // the difference between comfortable and coping.
  printf("%-10s %10llu\n", "reclaims:", static_cast<unsigned long long>(memory.faultReclaims));
  return 0;
}
