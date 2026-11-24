/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "desktopfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Writes the volume EmptyVolume lays out, for tools/emptyvolume_test.py to compare with what
// tools/mkdesktopfs.py makes and to check with its reader:
//
//   emptyvolume-test OUTPUT BLOCKS LABEL UUID TIME
//
// with the UUID as 32 hexadecimal digits. Only the blocks the volume uses are written: the used()
// blocks at its start, then the copy of the root area at its end, so OUTPUT is used() +
// kRootAreaBlocks blocks long however large the volume is.
int main(int argc, char **argv) {
  using namespace desktop::filesystem::desktopfs;

  if ((argc != 6) || (strlen(argv[4]) != 2 * kUuidSize)) {
    fprintf(stderr, "usage: emptyvolume-test OUTPUT BLOCKS LABEL UUID TIME\n");
    return 2;
  }

  uint8_t uuid[kUuidSize];
  for (size_t index = 0; index < kUuidSize; ++index) {
    char digits[3] = {argv[4][2 * index], argv[4][2 * index + 1], 0};
    uuid[index] = static_cast<uint8_t>(strtoul(digits, nullptr, 16));
  }

  EmptyVolume volume;
  if (!volume.layout(strtoull(argv[2], nullptr, 0), argv[3], uuid, strtoull(argv[5], nullptr, 0))) {
    fprintf(stderr, "emptyvolume-test: %s blocks cannot hold a volume.\n", argv[2]);
    return 1;
  }

  auto *output = fopen(argv[1], "wb");
  if (!output) {
    perror(argv[1]);
    return 1;
  }

  uint8_t block[kBlockSize];
  auto write = [&](uint64_t at) {
    volume.fill(at, block);
    return fwrite(block, kBlockSize, 1, output) == 1;
  };

  for (uint64_t at = 0; at < volume.used(); ++at) {
    if (!write(at)) {
      perror(argv[1]);
      return 1;
    }
  }

  for (auto at = volume.tail(); at < volume.tail() + kRootAreaBlocks; ++at) {
    if (!write(at)) {
      perror(argv[1]);
      return 1;
    }
  }
  return fclose(output) ? 1 : 0;
}
