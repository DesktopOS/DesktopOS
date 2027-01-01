/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's wireless firmware
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>

// Apple's firmware for its Broadcom cards, which may not be distributed. The Asahi installer, which
// puts m1n1 on a Mac, copies it from macOS to the boot partition, as a tar archive of files named
// as Linux names them. See firmware/README.md.
namespace desktop::bwfm {
// The files of a tar archive, by name. What each refers to is in the archive, which has to outlast
// it. A file that is a link to one before it has that one's contents.
class Archive {
public:
  // False if the archive is not one, or is cut off.
  bool read(std::span<const uint8_t> bytes);

  // The contents of a file, empty if there is none of that name.
  std::span<const uint8_t> find(std::string_view name) const;

private:
  std::map<std::string, std::span<const uint8_t>, std::less<>> files_;
};
} // namespace desktop::bwfm
