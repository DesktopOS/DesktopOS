/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An empty FAT32 volume, written to an image
 *   Desktop Core Program
 **********************************************************/
#include "fat.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Writes the volume mkfat makes to an image, for tools/fatvolume_test.py to read back.
//
//   fatvolume-tool IMAGE BLOCK-SIZE BLOCKS FIRST LABEL SERIAL TIME
//
// Only the blocks a formatter writes are written: the image is as long as the volume, and the rest
// is as it was. Prints "too small", "no label" or how many blocks were written.
int main(int argc, char *argv[]) {
  using namespace desktop::filesystem;
  if (argc != 8) {
    fprintf(stderr, "usage: fatvolume-tool IMAGE BLOCK-SIZE BLOCKS FIRST LABEL SERIAL TIME\n");
    return 2;
  }
  auto blockSize = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
  uint8_t label[fat::kLabelSize];
  if (!fat::encodeLabel(argv[5], label)) {
    printf("no label\n");
    return 0;
  }
  fat::EmptyVolume volume;
  if (!volume.layout(blockSize, strtoull(argv[3], nullptr, 10), strtoull(argv[4], nullptr, 10),
                     label, static_cast<uint32_t>(strtoul(argv[6], nullptr, 16)),
                     strtoull(argv[7], nullptr, 10))) {
    printf("too small\n");
    return 0;
  }

  // What is written has to read back as what was laid out.
  std::vector<uint8_t> block(blockSize);
  volume.fill(0, block.data());
  fat::Geometry geometry;
  const char *error = nullptr;
  const auto &laid = volume.geometry();
  if (!fat::readGeometry(block.data(), block.size(), geometry, error) ||
      (geometry.clusterCount != laid.clusterCount) ||
      (geometry.firstFatBlock != laid.firstFatBlock) ||
      (geometry.firstDataBlock != laid.firstDataBlock) ||
      (geometry.volumeSerial != laid.volumeSerial)) {
    fprintf(stderr, "the boot block does not read back: %s\n", error ? error : "it differs");
    return 1;
  }

  auto *file = fopen(argv[1], "r+b");
  if (!file) {
    perror(argv[1]);
    return 1;
  }
  for (uint64_t at = 0; at < volume.used(); ++at) {
    volume.fill(at, block.data());
    if (fwrite(block.data(), 1, block.size(), file) != block.size()) {
      perror(argv[1]);
      return 1;
    }
  }
  if (fclose(file)) {
    perror(argv[1]);
    return 1;
  }
  printf("%llu\n", static_cast<unsigned long long>(volume.used()));
  return 0;
}
