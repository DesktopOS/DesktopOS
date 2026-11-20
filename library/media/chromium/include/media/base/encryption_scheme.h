// Chromium's encryption schemes. The system decodes no protected content.
#pragma once
#include <cstdint>

namespace media {
enum class EncryptionScheme : uint8_t { kUnencrypted = 0, kCenc, kCbcs, kMaxValue = kCbcs };
} // namespace media
