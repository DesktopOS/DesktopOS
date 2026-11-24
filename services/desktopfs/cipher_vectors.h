/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "cipher.h"
#include "desktopfs.h"

#include <stdio.h>
#include <string.h>

// Known answers for desktopfs's cipher, which the build machine checks with cipher_test.cpp and the
// test suite checks on each architecture it runs on, since each has its own AES instructions.
namespace desktop::filesystem::desktopfs::vectors {

// The SHA-256 of `bytes`, in hexadecimal.
inline void digestOf(const uint8_t *bytes, size_t length, char into[65]) {
  Digest digest;
  digest.add(bytes, length);
  uint8_t result[kDigestSize];
  digest.finish(result);
  for (size_t at = 0; at < kDigestSize; ++at) {
    snprintf(into + 2 * at, 3, "%02x", result[at]);
  }
}

// Every check, with `report` told of each that fails. The number that failed.
template <typename Report> int checkCipher(Report report) {
  int failures = 0;
  if (!Cipher::available()) {
    report("this processor has no AES instructions");
    return 1;
  }

  // IEEE 1619-2007's XTS-AES-256 vector 10: a 512-byte data unit, 0xff its sequence number. A
  // 4096-byte unit's first 512 bytes are encrypted as that unit's are.
  static constexpr char kIeeeKey[] =
      "27182818284590452353602874713526624977572470936999595749669676273141592653589793238462643383"
      "279502884197169399375105820974944592";
  static constexpr uint8_t kIeeeStart[32] = {0x1c, 0x3b, 0x3a, 0x10, 0x2f, 0x77, 0x03, 0x86,
                                             0xe4, 0x83, 0x6c, 0x99, 0xe3, 0x70, 0xcf, 0x9b,
                                             0xea, 0x00, 0x80, 0x3f, 0x5e, 0x48, 0x23, 0x57,
                                             0xa4, 0xae, 0x12, 0xd4, 0x14, 0xa3, 0xe6, 0x3b};
  uint8_t key[kCipherKeySize];
  for (size_t at = 0; at < kCipherKeySize; ++at) {
    unsigned byte = 0;
    sscanf(kIeeeKey + 2 * at, "%2x", &byte);
    key[at] = static_cast<uint8_t>(byte);
  }

  static uint8_t data[kCipherBlock];
  for (size_t at = 0; at < kCipherBlock; ++at) {
    data[at] = static_cast<uint8_t>(at);
  }

  Cipher cipher;
  if (!cipher.setKey(key)) {
    report("the key was refused");
    return 1;
  }
  cipher.encrypt(0xff, data);
  if (memcmp(data, kIeeeStart, sizeof(kIeeeStart))) {
    report("IEEE 1619 vector 10 encrypted differently");
    ++failures;
  }

  // Whole blocks against OpenSSL's AES-256-XTS (EVP_aes_256_xts with the block number as the
  // little-endian tweak), as SHA-256s of the ciphertext, for a key and contents of a pattern.
  struct Known {
    uint64_t block;
    const char *digest;
  };
  static constexpr Known kKnown[] = {
      {0x0ull, "4821338ce4944c4d78d66ae99039dfbc80ee8ab17e5dc0f15e8e814a17c00a60"},
      {0x1ull, "97c45b51994b676486d7303b46031a6c7161b918d1ab7ec2225beedd90e7ab0e"},
      {0x1234567890ull, "bd2dcc62f4c3974b20093de5dd79bc880201b1593fef40e30b6b748e68bd7966"},
      {0xffffffffffffull, "e9381cb966cb1c7ef3861e47e286b5c1333209ef263f9fe7fc2b381a52a12ef8"},
  };
  for (size_t at = 0; at < kCipherKeySize; ++at) {
    key[at] = static_cast<uint8_t>(at * 7 + 1);
  }
  cipher.setKey(key);

  static uint8_t plain[kCipherBlock];
  for (size_t at = 0; at < kCipherBlock; ++at) {
    plain[at] = static_cast<uint8_t>(at * 13 + 5);
  }

  for (const auto &known : kKnown) {
    memcpy(data, plain, sizeof(data));
    cipher.encrypt(known.block, data);
    char digest[65];
    digestOf(data, sizeof(data), digest);
    if (strcmp(digest, known.digest)) {
      report("a block encrypted differently from OpenSSL");
      ++failures;
    }

    cipher.decrypt(known.block, data);
    if (memcmp(data, plain, sizeof(data))) {
      report("a block did not decrypt to what was encrypted");
      ++failures;
    }
  }

  cipher.clear();
  if (cipher.keyed()) {
    report("a cleared cipher kept its key");
    ++failures;
  }
  return failures;
}
} // namespace desktop::filesystem::desktopfs::vectors
