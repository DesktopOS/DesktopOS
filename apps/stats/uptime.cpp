/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   uptime
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <vector>

// How long the machine has been up, and how much of its processors it has used.
//
// Utilisation is one minus idle over uptime, per processor, which is why there is no busy counter
// anywhere: the two would be one number recorded twice and a machine where they disagreed would
// have no way to say which was right.
int main(int, char *[], char *[]) {
  std::vector<desktop::stats::Processor> processors;
  uint64_t upMicroseconds = 0;

  if (!desktop::stats::readProcessors(processors, upMicroseconds)) {
    fprintf(stderr, "uptime: could not read the machine's processors.\n");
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
