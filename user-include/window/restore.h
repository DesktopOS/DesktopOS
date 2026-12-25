/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How a window's program comes back to it
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem/view.h>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <vector>

// The record of library/window/restore.capnp as plain values, with the rules for what one may hold.
// Header-only, so what a program says of its windows can be tested on the build machine. See
// services/restore.md.
namespace desktop::window {

struct RestoreFile {
  std::string path;
  uint32_t line = 0;
  uint32_t column = 0;

  bool operator==(const RestoreFile &) const = default;
};

struct Restore {
  // Empty for the window library to choose one, which Window::restoreId then gives.
  std::string id;
  std::vector<std::string> arguments;
  std::vector<RestoreFile> files;
  std::string url;

  bool operator==(const Restore &) const = default;
};

inline constexpr size_t kMaximumRestoreId = 64;
inline constexpr size_t kMaximumRestoreFiles = 16;
inline constexpr size_t kMaximumRestoreArguments = 32;

// The most bytes a record's arguments, paths and URL come to together.
inline constexpr size_t kMaximumRestoreBytes = 8 * 1024;

// Whether an id may name a window, which makes it one a program can name a file by.
inline bool usableRestoreId(std::string_view id) {
  return !id.empty() && (id.size() <= kMaximumRestoreId) && std::ranges::all_of(id, [](char c) {
    return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) ||
           (c == '-');
  });
}

// Whether a record holds only what restore.capnp says one may.
inline bool acceptable(const Restore &restore) {
  if (!usableRestoreId(restore.id) || (restore.files.size() > kMaximumRestoreFiles) ||
      (restore.arguments.size() > kMaximumRestoreArguments) ||
      (!restore.files.empty() && !restore.url.empty())) {
    return false;
  }
  size_t bytes = restore.url.size();
  for (const auto &argument : restore.arguments) {
    if (!text::valid(argument) || (argument.find('\0') != std::string::npos)) {
      return false;
    }
    bytes += argument.size();
  }
  for (const auto &file : restore.files) {
    if (!filesystem::view::checkPath(file.path) || !text::valid(file.path)) {
      return false;
    }
    bytes += file.path.size();
  }
  auto plain = std::ranges::none_of(restore.url, [](char character) {
    auto byte = static_cast<unsigned char>(character);
    return (byte < 0x20) || (byte == 0x7f);
  });
  return plain && text::valid(restore.url) && (bytes <= kMaximumRestoreBytes);
}
} // namespace desktop::window
