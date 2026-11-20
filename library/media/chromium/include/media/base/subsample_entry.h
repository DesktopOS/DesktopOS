// Chromium's subsample of an encrypted buffer: how many bytes are clear, and how many enciphered
// after them. The system decodes no protected content, but the parsers name it.
#pragma once
#include <base/logging.h>
#include <cstddef>
#include <cstdint>
#include <media/base/ranges.h>
#include <vector>

namespace media {
struct SubsampleEntry {
  SubsampleEntry() = default;
  SubsampleEntry(uint32_t clear, uint32_t cypher) : clear_bytes(clear), cypher_bytes(cypher) {}
  bool operator==(const SubsampleEntry &) const = default;
  uint32_t clear_bytes = 0;
  uint32_t cypher_bytes = 0;
};

// The subsamples [start, end) makes of the encrypted ranges within it, the bytes after the last of
// which are clear.
inline std::vector<SubsampleEntry>
EncryptedRangesToSubsampleEntry(const uint8_t *start, const uint8_t *end,
                                const Ranges<const uint8_t *> &encrypted) {
  std::vector<SubsampleEntry> subsamples;
  auto at = start;
  for (size_t index = 0; index < encrypted.size(); ++index) {
    CHECK(encrypted.start(index) >= at && encrypted.end(index) <= end);
    subsamples.emplace_back(static_cast<uint32_t>(encrypted.start(index) - at),
                            static_cast<uint32_t>(encrypted.end(index) - encrypted.start(index)));
    at = encrypted.end(index);
  }
  if (at < end) {
    subsamples.emplace_back(static_cast<uint32_t>(end - at), 0);
  }
  return subsamples;
}
} // namespace media
