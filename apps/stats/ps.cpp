/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ps
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>
#include <vector>

// What is running.
//
// The identities here name processes in a diagnostic and nothing else: there is deliberately no
// call that turns one into a handle, so this reports and cannot act. Ending a process is the
// business of whatever holds a handle to it.
namespace {

void usage() {
  printf("usage: ps [-a]\n");
  printf("  -a  include the kernel and processes on their way out\n");
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto all = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-a")) {
      all = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      usage();
      return 0;
    } else {
      fprintf(stderr, "ps: %s is not an option.\n", argv[argument]);
      usage();
      return 1;
    }
  }

  desktop::stats::Snapshot snapshot;
  // Every field named, because they all default to true: leaving one out would read the mount
  // table and the device list on the way to printing a process list.
  if (!desktop::stats::read(snapshot, {.memory = true,
                                       .processors = true,
                                       .processes = true,
                                       .mounts = false,
                                       .devices = false,
                                       .allocator = false})) {
    fprintf(stderr, "ps: could not read the process list.\n");
    return 1;
  }

  using namespace desktop::stats::text;
  auto page = snapshot.memory.pageSize;

  printf("%6s %6s %4s %-9s %10s %10s %10s  %s\n", "PID", "PPID", "THR", "STATE", "RESIDENT",
         "PRIVATE", "TIME", "NAME");

  for (const auto &process : snapshot.processes) {
    // The kernel and anything already unwinding are left out by default. Both are real and neither
    // is what somebody asking what is running means; -a is there for when it is.
    if (!all && (process.system || (process.state != desktop::stats::Lifecycle::kRunning))) {
      continue;
    }

    printf("%6llu %6llu %4u %-9s %10s %10s %10s  %s\n", static_cast<unsigned long long>(process.id),
           static_cast<unsigned long long>(process.parentId), process.threads,
           lifecycleName(process.state), formatBytes(process.residentPages * page).c_str(),
           formatBytes(process.privatePages * page).c_str(),
           formatDuration(process.processorMicroseconds).c_str(), process.name.c_str());
  }

  return 0;
}
