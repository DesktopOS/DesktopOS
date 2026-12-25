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
#include <description/terminal.h>
#include <unistd.h>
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

  // A table in a Terminal that draws one, whose button types the command that goes to the volume
  // chosen, and text anywhere else.
  using namespace desktop::stats::text;
  desktop::description::Output output;
  auto &table = output.table;
  table.columns = {{.key = "volume", .title = "Volume"},
                   {.key = "size", .title = "Size", .alignEnd = true, .numeric = true},
                   {.key = "used", .title = "Used", .alignEnd = true, .numeric = true},
                   {.key = "free", .title = "Free", .alignEnd = true, .numeric = true},
                   {.key = "full", .title = "Full", .numeric = true, .meter = true},
                   {.key = "source", .title = "Source"}};
  table.commands = {{.title = "Go There", .command = "cd", .path = true}};
  addLine(output.text, "%-18s %10s %10s %10s %6s  %s", "MOUNTED ON", "SIZE", "USED", "FREE", "USE%",
          "SOURCE");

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
      addLine(output.text, "%-18s %10s %10s %10s %6s  %s", mount.target.c_str(), "-", "-", "-", "-",
              mount.source.c_str());
      table.rows.push_back(
          {.cells = {mount.target, "", "", "", "", mount.source}, .identity = mount.target});
      continue;
    }

    auto total = space.totalBlocks * space.blockSize;
    auto free = space.freeBlocks * space.blockSize;
    auto used = (total > free) ? (total - free) : 0;

    addLine(output.text, "%-18s %10s %10s %10s %6s  %s", mount.target.c_str(),
            formatBytes(total).c_str(), formatBytes(used).c_str(), formatBytes(free).c_str(),
            formatPercent(used, total).c_str(), mount.source.c_str());
    auto share = total ? static_cast<double>(used) / static_cast<double>(total) : 0;
    table.rows.push_back({.cells = {mount.target, formatBytes(total), formatBytes(used),
                                    formatBytes(free), formatPercent(used, total), mount.source},
                          .values = {std::nullopt, total, used, free, share, std::nullopt},
                          .identity = mount.target});
  }

  table.count = table.rows.size();
  if (!desktop::description::describe(STDOUT_FILENO, output)) {
    fputs(output.text.c_str(), stdout);
  }

  if (only && !found) {
    fprintf(stderr, "df: nothing is mounted at \"%s\".\n", only);
    return 1;
  }

  if (verbose) {
    printf("\n");
    printf("Free space is more than the bytes you can write: a copy-on-write volume also\n");
    printf("allocates metadata for each write, and deleting a file frees nothing a snapshot\n");
    printf("still holds.\n");
  }

  return 0;
}
