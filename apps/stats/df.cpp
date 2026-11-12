/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   df
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>
#include <vector>

// Shows how full each volume is.
//
// The free figure is not how much can be written, and on this system's own format it is far from
// it. A copy-on-write volume allocates new blocks for the data, for every pointer node on the path
// to it and for an object table page, so writing one byte of an existing file costs more than one
// block, and blocks a snapshot references are not freed when the file using them is deleted.
// Showing 100 MB free and then failing a 100 MB write is expected.
//
// It is printed because how full a volume is remains a real question, and this answers it
// accurately. -v prints a note about it, and services/storage.md explains in detail.
namespace {

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: df [-v] [target]\n");
  fprintf(out, "  -v  also explain what the free figure means\n");
  fprintf(out, "With a target, reports only the volume mounted there.\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto verbose = false;
  const char *only = nullptr;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-v")) {
      verbose = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else if (argv[argument][0] == '-') {
      fprintf(stderr, "df: %s is not an option.\n", argv[argument]);
      return usage(1);
    } else {
      only = argv[argument];
    }
  }

  std::vector<desktop::stats::Mount> mounts;
  if (!desktop::stats::readMounts(mounts)) {
    fprintf(stderr, "df: could not read the mount table.\n");
    return 1;
  }

  using namespace desktop::stats::text;
  printf("%-18s %10s %10s %10s %6s  %s\n", "MOUNTED ON", "SIZE", "USED", "FREE", "USE%", "SOURCE");

  auto found = 0;
  for (const auto &mount : mounts) {
    if (only && (mount.target != only)) {
      continue;
    }

    ++found;

    desktop::stats::Space space;
    if (!desktop::stats::readSpace(mount.target.c_str(), space) || !space.blockSize) {
      // A format that cannot report space gets a row without figures rather than no row, since the
      // volume is still mounted.
      printf("%-18s %10s %10s %10s %6s  %s\n", mount.target.c_str(), "-", "-", "-", "-",
             mount.source.c_str());
      continue;
    }

    auto total = space.totalBlocks * space.blockSize;
    auto free = space.freeBlocks * space.blockSize;
    auto used = (total > free) ? (total - free) : 0;

    printf("%-18s %10s %10s %10s %6s  %s\n", mount.target.c_str(), formatBytes(total).c_str(),
           formatBytes(used).c_str(), formatBytes(free).c_str(), formatPercent(used, total).c_str(),
           mount.source.c_str());
  }

  if (only && !found) {
    fprintf(stderr, "df: nothing is mounted at \"%s\".\n", only);
    return 1;
  }

  if (verbose) {
    printf("\nFree space counts blocks nothing reachable references, which is not the number of\n");
    printf("bytes you can write: a copy-on-write volume allocates blocks for the data, for the\n");
    printf("pointers above it and for the object table, and snapshots keep blocks that a\n");
    printf("deletion would otherwise free. See services/storage.md.\n");
  }

  return 0;
}
