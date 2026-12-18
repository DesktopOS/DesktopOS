/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The paths of the files Linux and the host both have
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <algorithm>
#include <ctype.h>
#include <filesystem/view.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <window/clipboard.h>

namespace desktop::vms::worker {

inline constexpr std::string_view kFileScheme = "file:";

inline int hexadecimal(char digit) {
  return (digit >= '0' && digit <= '9')   ? digit - '0'
         : (digit >= 'a' && digit <= 'f') ? digit - 'a' + 10
         : (digit >= 'A' && digit <= 'F') ? digit - 'A' + 10
                                          : -1;
}

// The path a file: address names, or nothing for any other, or one of another computer's.
inline std::optional<std::string> pathOf(std::string_view address) {
  if (address.size() < kFileScheme.size() ||
      !std::ranges::equal(address.substr(0, kFileScheme.size()), kFileScheme,
                          [](unsigned char a, char b) { return tolower(a) == b; })) {
    return std::nullopt;
  }
  address.remove_prefix(kFileScheme.size());
  if (address.starts_with("//")) {
    auto host = address.substr(2, address.find('/', 2) - 2);
    if (!host.empty() && (host != "localhost")) {
      return std::nullopt;
    }
    address.remove_prefix(2 + host.size());
  }
  std::string path;
  for (size_t at = 0; at < address.size(); ++at) {
    auto high =
        (address[at] == '%') && (at + 2 < address.size()) ? hexadecimal(address[at + 1]) : -1;
    auto low = (high >= 0) ? hexadecimal(address[at + 2]) : -1;
    if (low >= 0) {
      path.push_back(static_cast<char>(high * 16 + low));
      at += 2;
    } else {
      path.push_back(address[at]);
    }
  }
  if (!filesystem::view::checkPath(path) || path.contains('\0')) {
    return std::nullopt;
  }
  return path;
}

inline std::string addressOf(std::string_view path) {
  constexpr char kDigits[] = "0123456789ABCDEF";
  std::string address = "file://";
  for (auto byte : path) {
    auto code = static_cast<unsigned char>(byte);
    if (isalnum(code) || std::string_view("/-._~").contains(byte)) {
      address.push_back(byte);
    } else {
      address.push_back('%');
      address.push_back(kDigits[code >> 4]);
      address.push_back(kDigits[code & 15]);
    }
  }
  return address;
}

// Calls `each` with every line of a list of addresses but its comments.
template <typename Each> void lines(std::string_view list, Each each) {
  while (!list.empty()) {
    auto end = list.find('\n');
    auto line = list.substr(0, end);
    list = (end == std::string_view::npos) ? std::string_view() : list.substr(end + 1);
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    if (!line.empty() && !line.starts_with('#')) {
      each(line);
    }
  }
}

// `path` with `from`, a directory above it or itself, replaced by `to`.
inline std::string moved(std::string_view path, std::string_view from, std::string_view to) {
  std::string result(to);
  result += path.substr(from.size());
  return result;
}

// Whether `directory` is `path` or above it, as Linux compares names.
inline bool within(std::string_view directory, std::string_view path) {
  return !directory.empty() && path.starts_with(directory) &&
         ((path.size() == directory.size()) || (path[directory.size()] == '/'));
}

// Where Linux has all of the host's that it has, of which /User and /Volumes are at the same paths
// too (services/vms.md#shared-folders).
inline constexpr std::string_view kHostMount = "/run/desktop/host";

// `path` by its shortest name, and not through /Home, which is a link to the home directory on the
// user volume on both sides.
inline std::string direct(std::string_view path) {
  constexpr std::string_view kLink = "/Home";
  auto whole = filesystem::view::normal(path);
  return within(kLink, whole)
             ? moved(whole, kLink, std::string(filesystem::view::kUserVolume) + "/Home")
             : whole;
}

// Whether a path of the host's is the same one in Linux.
inline bool alike(std::string_view path) {
  return within(filesystem::view::kUserVolume, path) || within("/Volumes", path);
}

// Where the files both have are on each side: Linux's home directory, which the host has as a
// volume, and what a person shared. Built and tested on the build machine too.
class Places {
public:
  // `shared` says whether Linux has the host's `path`, and where `write`, may change it.
  explicit Places(std::function<bool(std::string_view path, bool write)> shared)
      : shared_(std::move(shared)) {}

  // Where the user's home directory in Linux is on the host, and in Linux; empty until known.
  void setHostHome(std::string path) { hostHome_ = std::move(path); }
  void setLinuxHome(std::string path) { linuxHome_ = std::move(path); }

  // Whether the host's `path` is in Linux's home directory.
  bool inHome(std::string_view path) const {
    return !hostHome_.empty() && filesystem::view::holds(hostHome_, path);
  }

  // The same file's path on the other side: empty for one of Linux's that the host does not have,
  // and for any of the host's, where Linux would have it.
  std::string toHost(std::string_view path) const {
    if (!filesystem::view::checkPath(path)) {
      return {};
    }
    auto whole = direct(path);
    if (!hostHome_.empty() && within(linuxHome_, whole)) {
      return moved(whole, linuxHome_, hostHome_);
    }
    if (within(kHostMount, whole)) {
      whole = moved(whole, kHostMount, {});
    } else if (!alike(whole)) {
      return {};
    }
    return !whole.empty() && shared_(whole, false) ? whole : std::string();
  }
  std::string toLinux(std::string_view path) const {
    if (inHome(path) && !linuxHome_.empty()) {
      return moved(filesystem::view::normal(path), hostHome_, linuxHome_);
    }
    auto whole = direct(path);
    return alike(whole) ? whole : std::string(kHostMount) + whole;
  }

  // A list of files' addresses (text/uri-list) with each file's on the other side in place of its
  // own.
  std::string listToHost(std::string_view list) const {
    std::string result;
    lines(list, [&](std::string_view line) {
      auto path = pathOf(line);
      auto there = path ? toHost(*path) : std::string();
      result += there.empty() ? std::string(line) : addressOf(there);
      result += "\r\n";
    });
    return result;
  }
  std::string listToLinux(std::string_view list) const {
    std::string result;
    lines(list, [&](std::string_view line) {
      auto path = pathOf(line);
      result += path ? addressOf(toLinux(*path)) : std::string(line);
      result += "\r\n";
    });
    return result;
  }

  // What a program on the host copied, as such a list for Linux.
  std::string listOf(const std::optional<window::ClipboardFiles> &files) const {
    std::string result;
    if (files) {
      for (const auto &path : files->paths) {
        result += addressOf(toLinux(path)) + "\r\n";
      }
    }
    return result;
  }

  // The host's own list of the files a list from Linux names, or nothing unless it has them all.
  std::optional<window::ClipboardFiles> filesIn(std::string_view list) const {
    window::ClipboardFiles files;
    auto all = true;
    lines(list, [&](std::string_view line) {
      auto path = pathOf(line);
      files.paths.push_back(path ? toHost(*path) : std::string());
      all = all && !files.paths.back().empty();
    });
    if (!all || files.paths.empty()) {
      return std::nullopt;
    }
    return files;
  }

private:
  std::function<bool(std::string_view path, bool write)> shared_;
  std::string hostHome_;
  std::string linuxHome_;
};
} // namespace desktop::vms::worker
