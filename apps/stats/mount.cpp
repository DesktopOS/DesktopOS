/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Shows the mounts the namespace assembled, and their sources.
//
// It reports without mounting. Programs cannot mount: the namespace probes every volume the
// partition layer finds and assembles the tree at boot, and mounts volumes that appear later
// automatically. There is nothing for a caller to request, so this takes no source or target.
namespace {

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: mount [-v]\n");
  fprintf(out, "  -v  also show each volume's label and stable identity\n");
  fprintf(out,
          "Reports what the namespace assembled. Volumes are probed and mounted automatically\n");
  fprintf(out, "as they appear; this command does not mount anything.\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto verbose = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-v")) {
      verbose = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "mount: %s is not an option.\n", argv[argument]);
      return usage(1);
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
