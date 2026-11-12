/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Lists running processes.
//
// Process IDs here are for display only: deliberately, nothing converts one into a handle, so this
// can report but not act. Ending a process is up to whatever holds a handle to it.
namespace {

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: ps [-a] [-t pid]\n");
  fprintf(out, "  -a      include the kernel and exiting processes\n");
  fprintf(out, "  -t pid  list that process's threads instead\n");
  return status;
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
    fprintf(stderr, "ps: \"%s\" is not a process ID.\n", text);
    return 1;
  }

  std::vector<desktop::stats::Thread> threads;
  if (!desktop::stats::readThreads(id, threads)) {
    fprintf(stderr, "ps: no process %llu.\n", static_cast<unsigned long long>(id));
    return 1;
  }

  printf("%8s %-9s %5s %5s %10s  %-5s  %s\n", "TID", "STATE", "PRI", "ABS", "TIME", "PAGER",
         "NAME");
  for (const auto &thread : threads) {
    printf("%8llu %-9s %5d %5u %10s  %-5s  %s\n", static_cast<unsigned long long>(thread.id),
           threadStateName(thread.state), thread.priority, thread.absolutePriority,
           desktop::stats::text::formatDuration(thread.processorMicroseconds).c_str(),
           thread.servicingPager ? "yes" : "no", thread.name.c_str());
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
        fprintf(stderr, "ps: -t requires a process ID.\n");
        return 1;
      }

      return listThreads(argv[argument]);
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "ps: %s is not an option.\n", argv[argument]);
      return usage(1);
    }
  }

  desktop::stats::Snapshot snapshot;
  // Every field set explicitly, since all default to true: omitting one would read the mount table
  // and device list just to print processes.
  if (!desktop::stats::read(snapshot, {.memory = true,
                                       .processors = true,
                                       .processes = true,
                                       .mounts = false,
                                       .devices = false,
                                       .allocator = false,
                                       .network = false,
                                       .energy = false})) {
    fprintf(stderr, "ps: could not read the process list.\n");
    return 1;
  }

  using namespace desktop::stats::text;
  auto page = snapshot.memory.pageSize;

  printf("%6s %4s %-9s %10s %10s %10s %10s  %s\n", "PID", "THR", "STATE", "RESIDENT", "PRIVATE",
         "OWNED", "TIME", "NAME");

  for (const auto &process : snapshot.processes) {
    // The kernel and exiting processes are hidden by default. Both are real, but neither is what
    // someone asking what is running means; -a shows them.
    if (!all && (process.system || (process.state != desktop::stats::Lifecycle::kRunning))) {
      continue;
    }

    printf("%6llu %4u %-9s %10s %10s %10s %10s  %s\n", static_cast<unsigned long long>(process.id),
           process.threads, lifecycleName(process.state),
           formatBytes(process.residentPages * page).c_str(),
           formatBytes(process.privatePages * page).c_str(),
           formatBytes(process.ownedPages * page).c_str(),
           formatDuration(process.processorMicroseconds).c_str(), process.name.c_str());
  }

  return 0;
}
