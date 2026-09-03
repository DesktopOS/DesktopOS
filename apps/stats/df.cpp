/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// How full each volume is.
//
// **What this prints is not how much can be written**, and on this system's own format it is not
// close. A copy-on-write volume spends new blocks for the data, for every pointer node on the path
// down to it and for a page of the object table, so writing one byte of an existing file costs more
// than one block -- and a block a snapshot still points at is not free after the file that used it
// is deleted. A hundred megabytes free followed by a write of a hundred megabytes failing is the
// ordinary case rather than a bug.
//
// It is printed anyway because "how full is this volume" is a real question and this is the honest
// answer to it. -v says so on the way past, and services/storage.md says it at length.
namespace {

void usage() {
  printf("usage: df [-v] [target]\n");
  printf("  -v  also note what free space does and does not promise\n");
  printf("With a target, reports only the volume mounted there.\n");
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto verbose = false;
  const char *only = nullptr;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-v")) {
      verbose = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      usage();
      return 0;
    } else if (argv[argument][0] == '-') {
      fprintf(stderr, "df: %s is not an option.\n", argv[argument]);
      usage();
      return 1;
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
      // A format that cannot say is a row with no numbers rather than a row that is not there: the
      // volume is mounted and that is worth seeing.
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
    printf("\nFree space is blocks nothing reachable points at, which is not bytes you can\n");
    printf("write: a copy-on-write volume spends blocks for the data, for the pointers above\n");
    printf("it and for the object table, and a snapshot holds blocks a deletion does not\n");
    printf("give back. See services/storage.md.\n");
  }

  return 0;
}
