/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot command line
 *   Desktop C++ Base Library
 **********************************************************/
#include <algorithm>
#include <base/commandline.h>
#include <base/system.h>
#include <base/system/system.h>

namespace desktop::base {

std::string commandLine() {
  // Asked for its size first, then read: the line does not change after boot.
  size_t length = 0;
  if (systemCommandLine(nullptr, &length) != SystemCallError::kBufferTooSmall) {
    return {};
  }

  std::string line(length, '\0');
  if (systemCommandLine(line.data(), &length) != SystemCallError::kSuccess) {
    return {};
  }

  // Without the terminator, which the length counts.
  line.resize(length - 1);
  return line;
}

std::optional<std::string> commandLineOption(std::string_view line, std::string_view key) {
  std::optional<std::string> found;

  for (size_t at = 0; at < line.size();) {
    auto end = line.find_first_of(" \t", at);
    if (end == std::string_view::npos) {
      end = line.size();
    }

    auto word = line.substr(at, end - at);
    at = end + 1;

    auto equals = word.find('=');
    if ((equals != std::string_view::npos) && (word.substr(0, equals) == key)) {
      found = std::string(word.substr(equals + 1));
    }
  }

  return found;
}

std::optional<std::string> commandLineOption(std::string_view key) {
  return commandLineOption(commandLine(), key);
}

} // namespace desktop::base
