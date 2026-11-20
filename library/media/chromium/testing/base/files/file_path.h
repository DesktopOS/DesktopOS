// Chromium's FilePath, for Chromium's tests: a path, as the build machine writes it.
#pragma once
#include <string>
#include <string_view>

namespace base {
class FilePath {
public:
  FilePath() = default;
  explicit FilePath(std::string_view path) : path_(path) {}
  const std::string &value() const { return path_; }
  bool empty() const { return path_.empty(); }
  FilePath Append(std::string_view component) const {
    return FilePath(path_.empty() || path_.ends_with('/') ? path_ + std::string(component)
                                                          : path_ + "/" + std::string(component));
  }
  FilePath AppendASCII(std::string_view component) const { return Append(component); }
  FilePath Append(const FilePath &component) const { return Append(component.path_); }
  std::string MaybeAsASCII() const { return path_; }

private:
  std::string path_;
};
} // namespace base
