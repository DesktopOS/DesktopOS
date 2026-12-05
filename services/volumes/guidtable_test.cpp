/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GUID partition tables: what the partition layer writes, on an image
 *   Desktop Core Program
 **********************************************************/
#include "guidtable.h"

#include <cstdio>
#include <cstring>
#include <sys/random.h>
#include <vector>

// Does to a disk image of 512-byte blocks what the partition layer does to a GPT disk before
// carving it (Registry::mendGuidTable in volumes.cpp): a primary table that does not check is made
// again from the backup, and a first-boot image's last partition takes the rest of the disk, the
// backup written before the primary. tools/guidtable_test.py makes the images with tools/gpt.py
// and reads the result back.
//
//   guidtable-tool IMAGE
//
// Prints what it did: "restored", "took" or "nothing", one per line, or "another layout" for a
// primary table it does not read, which it leaves alone.
namespace {

using namespace desktop::volumes;

constexpr uint32_t kBlock = 512;

bool transfer(FILE *file, bool writing, uint8_t *data, uint64_t block, uint64_t count) {
  if (fseeko(file, static_cast<off_t>(block * kBlock), SEEK_SET)) {
    return false;
  }
  auto bytes = static_cast<size_t>(count * kBlock);
  return writing ? (fwrite(data, 1, bytes, file) == bytes) && !fflush(file)
                 : (fread(data, 1, bytes, file) == bytes);
}
} // namespace

int main(int argc, char *argv[]) {
  if (argc != 2) {
    fprintf(stderr, "usage: guidtable-tool IMAGE\n");
    return 2;
  }

  auto *file = fopen(argv[1], "r+b");
  if (!file) {
    perror(argv[1]);
    return 1;
  }
  fseeko(file, 0, SEEK_END);
  auto diskBlocks = static_cast<uint64_t>(ftello(file)) / kBlock;

  size_t arrayLimit = (size_t{kGptMaxEntryCount} * kGptMaxEntrySize + kBlock - 1) / kBlock;
  std::vector<uint8_t> front((kGptHeaderBlock + 1 + arrayLimit) * kBlock);
  std::vector<uint8_t> back((arrayLimit + 1) * kBlock);
  if (!transfer(file, false, front.data(), 0, front.size() / kBlock)) {
    fprintf(stderr, "%s is too short.\n", argv[1]);
    return 1;
  }

  ArrayShape shape;
  auto *header = front.data() + kGptHeaderBlock * kBlock;
  if (!checkHeader(header, kBlock, diskBlocks, kGptHeaderBlock, shape) ||
      !checkArray(header, front.data() + shape.block * kBlock, shape)) {
    // As the service does, a primary of a layout this does not read is left alone.
    ArrayShape layout;
    if (headerChecks(header, kBlock) &&
        !checkHeader(header, kBlock, diskBlocks, kGptHeaderBlock, layout)) {
      printf("another layout\n");
      fclose(file);
      return 0;
    }
    ArrayShape backup;
    if (!transfer(file, false, back.data(), diskBlocks - 1, 1) ||
        !checkHeader(back.data(), kBlock, diskBlocks, diskBlocks - 1, backup) ||
        !transfer(file, false, back.data() + kBlock, backup.block, backup.blocks(kBlock)) ||
        !checkArray(back.data(), back.data() + kBlock, backup)) {
      fprintf(stderr, "%s has no partition table that checks.\n", argv[1]);
      return 1;
    }
    restoreFront(front.data(), back.data(), back.data() + kBlock, backup, kBlock, diskBlocks);
    if (!transfer(file, true, front.data() + kBlock, kGptHeaderBlock, 1 + backup.blocks(kBlock))) {
      perror(argv[1]);
      return 1;
    }
    printf("restored\n");
    shape = backup;
  }

  uint8_t fresh[16];
  if (getentropy(fresh, sizeof(fresh))) {
    perror("getentropy");
    return 1;
  }
  fresh[7] = static_cast<uint8_t>((fresh[7] & 0x0f) | 0x40);
  fresh[8] = static_cast<uint8_t>((fresh[8] & 0x3f) | 0x80);
  if (!takeDisk(front.data(), back.data(), kBlock, diskBlocks, fresh)) {
    printf("nothing\n");
    fclose(file);
    return 0;
  }

  auto arrayBlocks = shape.blocks(kBlock);
  if (!transfer(file, true, back.data(), diskBlocks - 1 - arrayBlocks, arrayBlocks + 1) ||
      !transfer(file, true, front.data(), 0, kGptHeaderBlock + 1 + arrayBlocks)) {
    perror(argv[1]);
    return 1;
  }
  printf("took\n");
  fclose(file);
  return 0;
}
