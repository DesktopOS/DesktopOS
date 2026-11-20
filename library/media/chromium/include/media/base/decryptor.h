// Chromium's decryptor, which only code for protected content names.
#pragma once
#include <media/base/decrypt_config.h>

namespace media {
class Decryptor {
public:
  enum Status { kSuccess, kNoKey, kNeedMoreData, kError, kStatusMax = kError };
};
} // namespace media
