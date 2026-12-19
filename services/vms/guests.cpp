/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What guests keep
 *   Desktop VM Manager
 **********************************************************/
#include "guests.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/exchange.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::vms::manager {
bool makeFolders(const std::vector<std::string> &folders) {
  for (const auto &folder : folders) {
    if ((mkdir(folder.c_str(), 0700) != 0) && (errno != EEXIST)) {
      return false;
    }
  }
  return true;
}

std::string readLine(const std::string &path) {
  auto *file = fopen(path.c_str(), "r");
  if (!file) {
    return {};
  }
  char line[512] = {};
  auto *read = fgets(line, sizeof(line), file);
  fclose(file);
  std::string found = read ? line : "";
  while (!found.empty() && (found.back() == '\n')) {
    found.pop_back();
  }
  return found;
}

bool writeLine(const std::string &path, const std::string &line) {
  auto temporary = path + ".new";
  auto *file = fopen(temporary.c_str(), "w");
  auto text = line + "\n";
  auto written = file && (fwrite(text.data(), 1, text.size(), file) == text.size());
  if (file) {
    written = (fclose(file) == 0) && written;
  }
  if (!written || (rename(temporary.c_str(), path.c_str()) != 0)) {
    auto error = errno;
    (void)unlink(temporary.c_str());
    errno = error;
    return false;
  }
  return true;
}

bool cloneFile(const std::string &from, const std::string &to) {
  auto source = open(from.c_str(), O_RDONLY | O_CLOEXEC);
  if (source < 0) {
    return false;
  }
  auto copy = open(to.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  auto made = (copy >= 0) && (fclone(copy, source) == 0) && (fsync(copy) == 0);
  auto error = errno;
  if (copy >= 0) {
    close(copy);
    if (!made) {
      (void)unlink(to.c_str());
    }
  }
  close(source);
  errno = error;
  return made;
}
} // namespace desktop::vms::manager
