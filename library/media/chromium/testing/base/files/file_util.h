// Reading a file whole, as Chromium's tests do.
#pragma once
#include <base/files/file_path.h>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace base {
inline std::optional<std::vector<uint8_t>> ReadFileToBytes(const FilePath &path) {
  std::ifstream file(path.value(), std::ios::binary);
  if (!file) {
    return std::nullopt;
  }
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
}

inline bool ReadFileToString(const FilePath &path, std::string *contents) {
  std::ifstream file(path.value(), std::ios::binary);
  if (!file) {
    return false;
  }
  contents->assign(std::istreambuf_iterator<char>(file), {});
  return true;
}
} // namespace base
