// Chromium's InMemoryUrlProtocol, for its tests: a file's contents, for FFmpegGlue to open.
#pragma once
#include <base/containers/span.h>
#include <cstdint>
#include <vector>

namespace media {
class InMemoryUrlProtocol {
public:
  InMemoryUrlProtocol(base::span<const uint8_t> contents, bool /*streaming*/)
      : contents_(contents.begin(), contents.end()) {}
  const std::vector<uint8_t> &contents() const { return contents_; }

private:
  std::vector<uint8_t> contents_;
};
} // namespace media
