// Chromium's pattern of enciphered and clear blocks. The system decodes no protected content.
#pragma once
#include <cstdint>

namespace media {
class EncryptionPattern {
public:
  EncryptionPattern() = default;
  EncryptionPattern(uint32_t crypt, uint32_t skip) : crypt_(crypt), skip_(skip) {}
  uint32_t crypt_byte_block() const { return crypt_; }
  uint32_t skip_byte_block() const { return skip_; }
  bool operator==(const EncryptionPattern &) const = default;

private:
  uint32_t crypt_ = 0, skip_ = 0;
};
} // namespace media
