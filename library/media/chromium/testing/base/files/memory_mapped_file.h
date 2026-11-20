// Chromium's MemoryMappedFile, for its tests: a file's contents, read whole rather than mapped.
#pragma once
#include <base/containers/span.h>
#include <base/files/file_util.h>

namespace base {
class MemoryMappedFile {
public:
  [[nodiscard]] bool Initialize(const FilePath &path) {
    auto read = ReadFileToBytes(path);
    if (read) {
      bytes_ = std::move(*read);
    }
    return bool(read);
  }
  bool IsValid() const { return !bytes_.empty(); }
  const uint8_t *data() const { return bytes_.data(); }
  size_t length() const { return bytes_.size(); }
  size_t size() const { return bytes_.size(); }
  span<const uint8_t> bytes() const { return bytes_; }

private:
  std::vector<uint8_t> bytes_;
};
} // namespace base
