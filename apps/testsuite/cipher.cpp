/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test suite
 *   Desktop Core Program
 **********************************************************/
#include "../../services/desktopfs/cipher_vectors.h"

#include <base/log.h>
#include <time.h>
#include <vector>

// desktopfs's cipher against its known answers on this machine's AES instructions, which differ by
// architecture: the build machine checks only its own (services/desktopfs/cipher_test.cpp).
int useCipher() {
  return desktop::filesystem::desktopfs::vectors::checkCipher(
      [](const char *what) { desktop::base::logError("Cipher: %s.", what); });
}

// measure=crypto: how fast this machine's AES instructions encrypt and decrypt desktopfs blocks, a
// block at a time over buffers of one block, of a 64 KiB run and of a 1 MiB one, each passed over
// until 256 MiB has gone through, on one thread. See services/encryption-proposal.md#performance.
int measureCrypto() {
  namespace desktopfs = desktop::filesystem::desktopfs;
  if (!desktopfs::Cipher::available()) {
    desktop::base::logError("Cipher: this processor has no AES instructions to measure.");
    return 1;
  }

  uint8_t key[desktopfs::kCipherKeySize];
  for (size_t at = 0; at < sizeof(key); ++at) {
    key[at] = static_cast<uint8_t>(at * 29 + 3);
  }
  desktopfs::Cipher cipher;
  cipher.setKey(key);

  constexpr size_t kTotal = 256 * 1024 * 1024;
  std::vector<uint8_t> buffer(1024 * 1024);
  for (size_t at = 0; at < buffer.size(); ++at) {
    buffer[at] = static_cast<uint8_t>(at);
  }

  auto now = [] {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) / 1e9;
  };

  for (size_t size : {desktopfs::kCipherBlock, size_t{64 * 1024}, size_t{1024 * 1024}}) {
    double seconds[2] = {};
    for (auto decrypting : {false, true}) {
      auto start = now();
      for (size_t done = 0; done < kTotal; done += size) {
        for (size_t at = 0; at < size; at += desktopfs::kCipherBlock) {
          auto block = (done + at) / desktopfs::kCipherBlock;
          if (decrypting) {
            cipher.decrypt(block, buffer.data() + at);
          } else {
            cipher.encrypt(block, buffer.data() + at);
          }
        }
      }
      seconds[decrypting] = now() - start;
    }

    desktop::base::logInfo("Cipher: AES-256-XTS over %zu KiB at a time: encrypting %.0f MB/s, "
                           "decrypting %.0f MB/s.",
                           size / 1024, kTotal / seconds[0] / 1e6, kTotal / seconds[1] / 1e6);
  }
  return 0;
}
