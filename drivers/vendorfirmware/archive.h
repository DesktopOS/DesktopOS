/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An archive of firmware
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace desktop::drivers {
// The files of a tar archive, by name: where each one's contents are, for whoever has the archive
// to read. A file that is a link to one before it has that one's contents.
class Archive {
public:
  struct File {
    uint64_t offset = 0;
    uint64_t size = 0;
  };

  // Fills `bytes` from the archive at `offset`. False if it cannot.
  using Reader = std::function<bool(uint64_t offset, std::span<uint8_t> bytes)>;

  // Reads the archive's headers through `read`. False if the `size` bytes are not an archive, or
  // are one that is cut off.
  bool index(uint64_t size, const Reader &read);

  std::optional<File> find(std::string_view name) const;

private:
  std::map<std::string, File, std::less<>> files_;
};
} // namespace desktop::drivers
