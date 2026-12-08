/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SHA-256 and hexadecimal
 *   Desktop Setup Library
 **********************************************************/
#include "digest.h"

#include <openssl/evp.h>

namespace desktop::setup {

std::string hex(const uint8_t *bytes, size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (size_t index = 0; index < size; ++index) {
    text += kDigits[bytes[index] >> 4];
    text += kDigits[bytes[index] & 0xf];
  }
  return text;
}

std::string sha256(const std::vector<uint8_t> &contents) {
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (!EVP_Digest(contents.data(), contents.size(), digest, &size, EVP_sha256(), nullptr)) {
    return {};
  }
  return hex(digest, size);
}
} // namespace desktop::setup
