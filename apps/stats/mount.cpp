/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   mount
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>
#include <vector>

// What the namespace assembled, and out of what.
//
// It reports and does not mount. Mounting here is not a verb a program has: the namespace probes
// every volume the partition layer found and assembles the tree at boot, and a volume that appears
// afterwards is mounted because it appeared. There is nothing for a caller to ask for, which is why
// this takes no source and no target.
namespace {

void usage() {
  printf("usage: mount [-v]\n");
  printf("  -v  also show each volume's label and stable identity\n");
  printf("Reports what the namespace assembled. Nothing here mounts anything: volumes are\n");
  printf("probed and mounted as they appear.\n");
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto verbose = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-v")) {
      verbose = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      usage();
      return 0;
    } else {
      fprintf(stderr, "mount: %s is not an option.\n", argv[argument]);
      usage();
      return 1;
    }
  }

  std::vector<desktop::stats::Mount> mounts;
  if (!desktop::stats::readMounts(mounts)) {
    fprintf(stderr, "mount: could not read the mount table.\n");
    return 1;
  }

  for (const auto &entry : mounts) {
    printf("%s on %s type %s (%s)\n", entry.source.c_str(), entry.target.c_str(),
           entry.format.c_str(), entry.readOnly ? "ro" : "rw");

    if (verbose) {
      printf("    label \"%s\", identity %s, device %llu, read by %s\n", entry.label.c_str(),
             entry.identifier.c_str(), static_cast<unsigned long long>(entry.device),
             entry.service.c_str());
    }
  }

  return 0;
}
