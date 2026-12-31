/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands' output as files
 *   Desktop Core Program
 **********************************************************/
#include "outputs.h"

#include <cerrno>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <settings/state.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::terminal {
namespace {
constexpr time_t kKeptFor = 24 * 60 * 60;
constexpr std::string_view kSuffix = ".txt";

void removeOld(const std::string &directory) {
  auto *entries = ::opendir(directory.c_str());
  if (!entries) {
    return;
  }
  auto now = ::time(nullptr);
  while (const auto *entry = ::readdir(entries)) {
    auto path = directory + "/" + entry->d_name;
    struct stat about{};
    if (path.ends_with(kSuffix) && ::lstat(path.c_str(), &about) == 0 && S_ISREG(about.st_mode) &&
        about.st_mtime + kKeptFor < now) {
      (void)::unlink(path.c_str());
    }
  }
  ::closedir(entries);
}
} // namespace

std::string keepOutput(std::string_view name, std::string_view text) {
  auto directory = settings::state::file("Terminal", "Output");
  ::mkdir(directory.substr(0, directory.rfind('/')).c_str(), 0700);
  ::mkdir(directory.c_str(), 0700);
  removeOld(directory);

  // A number after the name where there is one of it already, which an editor may have open.
  constexpr int kMost = 1000;
  std::string path;
  int file = -1;
  for (int number = 1; file < 0 && number <= kMost; ++number) {
    path = directory + "/" + std::string(name) +
           (number > 1 ? " " + std::to_string(number) : std::string()) + std::string(kSuffix);
    file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0 && errno != EEXIST) {
      return {};
    }
  }
  if (file < 0) {
    return {};
  }
  while (!text.empty()) {
    auto wrote = ::write(file, text.data(), text.size());
    if (wrote <= 0) {
      auto error = wrote ? errno : EIO;
      ::close(file);
      (void)::unlink(path.c_str());
      errno = error;
      return {};
    }
    text.remove_prefix(static_cast<size_t>(wrote));
  }
  ::close(file);
  return path;
}

} // namespace desktop::terminal
