/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// /dev through the C library as a program and a shell use it: what it lists and stat() reports,
// /dev/null, /dev/zero and /dev/urandom read and written, and redirected in a shell. See
// services/files.md#devices.
namespace desktop::device_test {
namespace {

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("/dev: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

void listing(Checks &checks) {
  struct stat devices = {};
  struct stat system = {};
  checks.check((stat("/dev", &devices) == 0) && S_ISDIR(devices.st_mode),
               "/dev is not a directory");
  checks.check((stat("/Desktop", &system) == 0) && (devices.st_dev != system.st_dev),
               "/dev is not a mount of its own");

  std::vector<std::string> characters;
  if (auto *directory = opendir("/dev")) {
    while (auto *entry = readdir(directory)) {
      if (entry->d_type == DT_CHR) {
        characters.emplace_back(entry->d_name);
      }
    }
    closedir(directory);
  }
  for (const auto *name : {"null", "zero", "urandom"}) {
    checks.check(std::find(characters.begin(), characters.end(), name) != characters.end(),
                 "a device is not listed as a character device");
  }

  struct stat null = {};
  struct stat random = {};
  checks.check((stat("/dev/null", &null) == 0) && S_ISCHR(null.st_mode) && (null.st_mode & S_IWOTH),
               "/dev/null is not a writable character device");
  checks.check((stat("/dev/urandom", &random) == 0) && S_ISCHR(random.st_mode),
               "/dev/urandom is not a character device");
  checks.check(null.st_ino && (null.st_ino != random.st_ino) && (null.st_dev == devices.st_dev),
               "the devices do not have identities of their own on /dev");

  errno = 0;
  checks.check((open("/dev/nothing", O_RDONLY) < 0) && (errno == ENOENT),
               "opening a missing device did not fail with ENOENT");
  checks.check(open("/dev/made", O_WRONLY | O_CREAT, 0644) < 0, "a name was created in /dev");
  checks.check((open("/dev/null", O_RDONLY | O_DIRECTORY) < 0) && (errno == ENOTDIR),
               "/dev/null opened as a directory");
}

void discards(Checks &checks) {
  int null = open("/dev/null", O_RDWR | O_TRUNC);
  if (!checks.check(null >= 0, "opening /dev/null failed")) {
    return;
  }

  char byte = 0;
  struct stat described = {};
  checks.check(write(null, "gone", 4) == 4, "writing /dev/null did not take everything");
  checks.check(read(null, &byte, 1) == 0, "reading /dev/null did not end at once");
  checks.check(!isatty(null), "/dev/null is a terminal");
  checks.check((fstat(null, &described) == 0) && S_ISCHR(described.st_mode),
               "fstat on /dev/null is not a character device");
  checks.check((lseek(null, 0, SEEK_SET) < 0) && (errno == ESPIPE), "/dev/null could be seeked");

  // Through a duplicate, then after the original is closed.
  int copy = dup(null);
  close(null);
  checks.check((copy >= 0) && (write(copy, "more", 4) == 4), "a duplicate of /dev/null failed");
  if (copy >= 0) {
    close(copy);
  }
}

void generates(Checks &checks) {
  int random = open("/dev/urandom", O_RDONLY);
  if (!checks.check(random >= 0, "opening /dev/urandom failed")) {
    return;
  }

  uint8_t first[64] = {};
  uint8_t second[64] = {};
  checks.check(read(random, first, sizeof(first)) == sizeof(first), "a short /dev/urandom read");
  checks.check(read(random, second, sizeof(second)) == sizeof(second), "a short /dev/urandom read");
  checks.check(memcmp(first, second, sizeof(first)) != 0, "two /dev/urandom reads were the same");
  checks.check(std::any_of(std::begin(first), std::end(first), [](uint8_t b) { return b != 0; }),
               "/dev/urandom read zeroes");

  // More than one message carries, which a read may return part of.
  std::vector<uint8_t> large(100 * 1024);
  size_t filled = 0;
  while (filled < large.size()) {
    auto got = read(random, large.data() + filled, large.size() - filled);
    if (got <= 0) {
      break;
    }
    filled += static_cast<size_t>(got);
  }
  checks.check(filled == large.size(), "a large /dev/urandom read ended early");
  close(random);

  int zero = open("/dev/zero", O_RDWR);
  if (checks.check(zero >= 0, "opening /dev/zero failed")) {
    std::vector<uint8_t> zeroes(100 * 1024, 0xff);
    checks.check(read(zero, zeroes.data(), zeroes.size()) > 0, "reading /dev/zero ended");
    checks.check(zeroes[0] == 0, "/dev/zero read something other than zeroes");
    checks.check(write(zero, "gone", 4) == 4, "writing /dev/zero did not take everything");
    close(zero);
  }

  int written = open("/dev/urandom", O_WRONLY);
  checks.check((written >= 0) && (write(written, "seed", 4) == 4), "writing /dev/urandom failed");
  if (written >= 0) {
    close(written);
  }
}

// A shell reads and redirects them as a script would, in its own process and in the children it
// gives them to.
void shell(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe")) {
    return;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
  const char *arguments[] = {
      "zsh", "-fc",
      "toybox head -c 40000 /dev/urandom | toybox wc -c; toybox head -c 3 /dev/zero | toybox wc "
      "-c; "
      "echo gone > /dev/null; "
      "toybox echo gone too > /dev/null; toybox cat /dev/null | toybox wc -c",
      nullptr};
  char *environment[] = {const_cast<char *>("PATH=/Desktop/Tools:/Desktop/Apps"), nullptr};
  pid_t child = -1;
  auto error = posix_spawnp(&child, "zsh", &actions, nullptr, const_cast<char *const *>(arguments),
                            environment);
  posix_spawn_file_actions_destroy(&actions);
  close(ends[1]);

  std::string output;
  if (checks.check(!error, "starting zsh failed")) {
    char buffer[256];
    ssize_t got;
    while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
      output.append(buffer, static_cast<size_t>(got));
    }
    int status = 0;
    checks.check((waitpid(child, &status, 0) == child) && WIFEXITED(status) && !WEXITSTATUS(status),
                 "zsh failed");
  }
  close(ends[0]);

  std::erase(output, ' ');
  if (!checks.check(output == "40000\n3\n0\n", "the shell's devices did not behave")) {
    desktop::base::logError("/dev: the shell wrote \"%s\".", output.c_str());
  }
}
} // namespace
} // namespace desktop::device_test

int useDeviceFiles() {
  using namespace desktop::device_test;
  Checks checks;
  listing(checks);
  discards(checks);
  generates(checks);
  shell(checks);
  return checks.failures;
}
