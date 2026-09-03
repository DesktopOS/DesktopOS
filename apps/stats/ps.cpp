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
#include <cstdlib>
#include <cstring>
#include <vector>

// What is running.
//
// The identities here name processes in a diagnostic and nothing else: there is deliberately no
// call that turns one into a handle, so this reports and cannot act. Ending a process is the
// business of whatever holds a handle to it.
namespace {

void usage() {
  printf("usage: ps [-a] [-t pid]\n");
  printf("  -a      include the kernel and processes on their way out\n");
  printf("  -t pid  list that process's threads instead\n");
}

const char *threadStateName(desktop::stats::ThreadState state) {
  switch (state) {
  case desktop::stats::ThreadState::kStarting:
    return "starting";
  case desktop::stats::ThreadState::kReady:
    return "ready";
  case desktop::stats::ThreadState::kRunning:
    return "running";
  case desktop::stats::ThreadState::kWaiting:
    return "waiting";
  case desktop::stats::ThreadState::kEnding:
    return "ending";
  }

  return "unknown";
}

int listThreads(const char *text) {
  char *end = nullptr;
  auto id = strtoull(text, &end, 10);
  if ((end == text) || *end) {
    fprintf(stderr, "ps: \"%s\" is not a process identity.\n", text);
    return 1;
  }

  std::vector<desktop::stats::Thread> threads;
  if (!desktop::stats::readThreads(id, threads)) {
    fprintf(stderr, "ps: no process %llu.\n", static_cast<unsigned long long>(id));
    return 1;
  }

  printf("%8s %-9s %5s %5s %10s  %s\n", "TID", "STATE", "PRI", "ABS", "TIME", "PAGER");
  for (const auto &thread : threads) {
    printf("%8llu %-9s %5d %5u %10s  %s\n", static_cast<unsigned long long>(thread.id),
           threadStateName(thread.state), thread.priority, thread.absolutePriority,
           desktop::stats::text::formatDuration(thread.processorMicroseconds).c_str(),
           thread.servicingPager ? "yes" : "no");
  }

  return 0;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto all = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-a")) {
      all = true;
    } else if (!strcmp(argv[argument], "-t")) {
      if (++argument == argc) {
        fprintf(stderr, "ps: -t wants a process identity.\n");
        return 1;
      }

      return listThreads(argv[argument]);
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
