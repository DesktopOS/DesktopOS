/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   uptime
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <vector>

// Shows uptime and processor utilization.
//
// Utilization is one minus idle over uptime, per processor; there is deliberately no busy counter,
// since the two would record one number twice with no way to tell which was right if they
// disagreed.
int main(int, char *[], char *[]) {
  std::vector<desktop::stats::Processor> processors;
  uint64_t upMicroseconds = 0;

  if (!desktop::stats::readProcessors(processors, upMicroseconds)) {
    fprintf(stderr, "uptime: could not read processor statistics.\n");
    return 1;
  }

  using namespace desktop::stats::text;
  printf("up %s, %zu processor%s\n", formatDuration(upMicroseconds).c_str(), processors.size(),
         (processors.size() == 1) ? "" : "s");

  uint64_t busy = 0;
  for (const auto &processor : processors) {
    auto idle = processor.idleMicroseconds;
    busy += (upMicroseconds > idle) ? (upMicroseconds - idle) : 0;
  }

  printf("busy %s of %s (%s)\n", formatDuration(busy).c_str(),
         formatDuration(upMicroseconds * processors.size()).c_str(),
         formatPercent(busy, upMicroseconds * processors.size()).c_str());

  for (const auto &processor : processors) {
    auto idle = processor.idleMicroseconds;
    auto used = (upMicroseconds > idle) ? (upMicroseconds - idle) : 0;
    printf("  cpu %u  %6s  %s\n", processor.number, formatPercent(used, upMicroseconds).c_str(),
           processor.idle ? "idle" : "running");
  }

  return 0;
}
