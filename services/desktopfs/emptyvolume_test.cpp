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
#include <vector>

// Writes the volume EmptyVolume lays out, for tools/emptyvolume_test.py to compare with what
// tools/mkdesktopfs.py makes and to check with its reader:
//
//   emptyvolume-test OUTPUT BLOCKS LABEL UUID TIME FLAGS [KEY]
//
// with the UUID as 32 hexadecimal digits and FLAGS the superblock's, such as kVolumeUser. With KEY,
// 128 hexadecimal digits, the volume is encrypted under it, and its key area holds kKeys. Only the
// blocks the volume uses are written, those of its runs(), each as its number, eight bytes
// little-endian, then its contents, so OUTPUT is as long as what the volume uses however large the
// volume is.
namespace {

// What an encrypted volume's key area holds here, which tools/emptyvolume_test.py writes too.
constexpr char kKeys[] = "the key area of an empty volume";

void parseHex(const char *text, uint8_t *into, size_t length) {
  for (size_t index = 0; index < length; ++index) {
    char digits[3] = {text[2 * index], text[2 * index + 1], 0};
    into[index] = static_cast<uint8_t>(strtoul(digits, nullptr, 16));
  }
}
} // namespace

int main(int argc, char **argv) {
  using namespace desktop::filesystem::desktopfs;

  if (((argc != 7) && (argc != 8)) || (strlen(argv[4]) != 2 * kUuidSize) ||
      ((argc == 8) && (strlen(argv[7]) != 2 * kCipherKeySize))) {
    fprintf(stderr, "usage: emptyvolume-test OUTPUT BLOCKS LABEL UUID TIME FLAGS [KEY]\n");
    return 2;
  }

  uint8_t uuid[kUuidSize];
  parseHex(argv[4], uuid, kUuidSize);

  Cipher cipher;
  if (argc == 8) {
    uint8_t key[kCipherKeySize];
    parseHex(argv[7], key, kCipherKeySize);
    if (!cipher.setKey(key)) {
      fprintf(stderr, "emptyvolume-test: this machine has no AES instructions.\n");
      return 1;
    }
  }

  EmptyVolume volume;
  std::vector<uint8_t> keys(kKeys, kKeys + sizeof(kKeys) - 1);
  if (!volume.layout(strtoull(argv[2], nullptr, 0), argv[3], uuid, strtoull(argv[5], nullptr, 0),
                     cipher.keyed() ? &cipher : nullptr, keys,
                     static_cast<uint16_t>(strtoul(argv[6], nullptr, 0)))) {
    fprintf(stderr, "emptyvolume-test: %s blocks cannot hold a volume.\n", argv[2]);
    return 1;
  }

  auto *output = fopen(argv[1], "wb");
  if (!output) {
    perror(argv[1]);
    return 1;
  }

  uint8_t block[kBlockSize];
  for (const auto &[first, end] : volume.runs()) {
    for (auto at = first; at < end; ++at) {
      uint8_t number[8];
      for (unsigned byte = 0; byte < sizeof(number); ++byte) {
        number[byte] = static_cast<uint8_t>(at >> (8 * byte));
      }
      volume.fill(at, block);
      if ((fwrite(number, sizeof(number), 1, output) != 1) ||
          (fwrite(block, kBlockSize, 1, output) != 1)) {
        perror(argv[1]);
        return 1;
      }
    }
  }
  return fclose(output) ? 1 : 0;
}
