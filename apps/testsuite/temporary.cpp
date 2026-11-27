/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <base/system/process.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <vector>

// /tmp, the file system held in memory, through the C library as a program uses it: files written
// and read back, truncation, removal while open, the limit, and what statvfs reports. See
// services/files.md#temporary-files.
namespace desktop::temporary_test {
namespace {

constexpr size_t kPageSize = 0x1000;
constexpr const char *kRoot = "/tmp/temporary-test";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("/tmp: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

std::string in(const char *name) { return std::string(kRoot) + "/" + name; }

std::vector<std::string> namesIn(const std::string &path) {
  std::vector<std::string> names;
  if (auto *directory = opendir(path.c_str())) {
    while (auto *entry = readdir(directory)) {
      if ((strcmp(entry->d_name, ".") != 0) && (strcmp(entry->d_name, "..") != 0)) {
        names.emplace_back(entry->d_name);
      }
    }
    closedir(directory);
  }
  return names;
}

bool listed(const std::string &directory, const char *name) {
  auto names = namesIn(directory);
  return std::find(names.begin(), names.end(), name) != names.end();
}

// Everything from the start of a descriptor.
std::string contents(int descriptor) {
  std::string read;
  if (lseek(descriptor, 0, SEEK_SET) != 0) {
    return read;
  }

  char buffer[512];
  for (;;) {
    auto got = ::read(descriptor, buffer, sizeof(buffer));
    if (got <= 0) {
      break;
    }
    read.append(buffer, static_cast<size_t>(got));
  }
  return read;
}

std::string contents(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return "(absent)";
  }
  auto read = contents(descriptor);
  close(descriptor);
  return read;
}

bool writeAll(int descriptor, const std::string &bytes) {
  return write(descriptor, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
}

// Waits for /tmp's free space to reach `wanted`. A closed file is let go once the service notices
// its channel closed, which is not ordered with the next request to the namespace.
bool freeReaches(uint64_t wanted) {
  timespec pause{0, 20 * 1000 * 1000};
  for (unsigned attempt = 0; attempt < 100; ++attempt) {
    struct statvfs room = {};
    if ((statvfs("/tmp", &room) == 0) && (room.f_bfree == wanted)) {
      return true;
    }
    nanosleep(&pause, nullptr);
  }
  return false;
}

// What statvfs reports: the limit as the total, and a file's length, rounded to pages, as what it
// takes. First, while nothing else here holds anything.
void space(Checks &checks) {
  struct statvfs before = {};
  if (!checks.check(statvfs("/tmp", &before) == 0, "statvfs failed")) {
    return;
  }

  checks.check(before.f_frsize == kPageSize, "space is not counted in pages");
  checks.check(before.f_blocks && (before.f_bfree <= before.f_blocks),
               "the total and free space disagree");

  auto path = in("space");
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_EXCL, 0644);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }

  // Three pages and a byte take four.
  checks.check(writeAll(descriptor, std::string(3 * kPageSize + 1, 's')), "writing failed");
  struct statvfs during = {};
  checks.check((statvfs("/tmp", &during) == 0) && (during.f_bfree + 4 == before.f_bfree),
               "a file's pages were not counted against the space");

  // Past the limit is refused, before any memory is touched, and leaves the length alone.
  errno = 0;
  checks.check(ftruncate(descriptor, static_cast<off_t>((before.f_blocks + 1) * kPageSize)) != 0 &&
                   (errno == ENOSPC),
               "a length past the limit was not refused with ENOSPC");
  struct stat held = {};
  checks.check((fstat(descriptor, &held) == 0) && (held.st_size == 3 * kPageSize + 1),
               "a refused length changed the file");

  close(descriptor);
  checks.check(unlink(path.c_str()) == 0, "removing the file failed");
  checks.check(freeReaches(before.f_bfree), "a removed file's space was not given back");
}

// A file written, read back by another name differing in case, renamed over another, and its
// directory listed.
void names(Checks &checks) {
  auto path = in("file.txt");
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_EXCL, 0644);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }

  const std::string held = "Held in memory.\n";
  checks.check(writeAll(descriptor, held), "writing failed");
  checks.check(contents(descriptor) == held, "a file did not read back what was written");
  close(descriptor);

  checks.check(contents(in("FILE.TXT")) == held, "names are not matched with case folded");
  checks.check(listed(kRoot, "file.txt"), "a file was not listed");
  errno = 0;
  checks.check((open(path.c_str(), O_CREAT | O_RDWR | O_EXCL, 0644) < 0) && (errno == EEXIST),
               "creating an existing name did not fail with EEXIST");

  auto other = in("other.txt");
  descriptor = open(other.c_str(), O_CREAT | O_WRONLY, 0644);
  checks.check((descriptor >= 0) && writeAll(descriptor, "Replaces it.\n"),
               "writing a second file failed");
  close(descriptor);

  checks.check(rename(other.c_str(), path.c_str()) == 0, "renaming over a file failed");
  checks.check(contents(path) == "Replaces it.\n", "a rename did not replace the destination");
  checks.check(!listed(kRoot, "other.txt"), "a renamed file kept its old name");
  checks.check(unlink(path.c_str()) == 0, "removing a file failed");
}

// Shrinking zeroes what was past the new end, so growing again reads zeroes rather than the old
// bytes.
void truncation(Checks &checks) {
  auto path = in("truncated");
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR, 0644);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }

  constexpr size_t kLength = 3 * kPageSize + 100;
  constexpr size_t kShort = kPageSize + 904;
  checks.check(writeAll(descriptor, std::string(kLength, 'x')), "writing failed");
  checks.check(ftruncate(descriptor, kShort) == 0, "shrinking failed");
  checks.check(ftruncate(descriptor, kLength) == 0, "growing failed");

  auto read = contents(descriptor);
  auto expected = std::string(kShort, 'x') + std::string(kLength - kShort, '\0');
  checks.check(read == expected, "shrinking and growing again did not read as zeroes past the cut");

  close(descriptor);
  unlink(path.c_str());
}

// A file is still there for whoever has it open after its name is removed, which is what tmpfile()
// relies on.
void removedWhileOpen(Checks &checks) {
  auto path = in("held");
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR, 0644);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }

  checks.check(writeAll(descriptor, "Still here."), "writing failed");
  checks.check(unlink(path.c_str()) == 0, "removing an open file failed");

  struct stat gone = {};
  checks.check(stat(path.c_str(), &gone) != 0, "a removed name could still be found");
  checks.check(!listed(kRoot, "held"), "a removed name was still listed");

  checks.check(writeAll(descriptor, " And growing."), "writing a removed file failed");
  checks.check(contents(descriptor) == "Still here. And growing.",
               "a removed file lost its contents while open");
  close(descriptor);

  auto *made = tmpfile();
  if (checks.check(made != nullptr, "tmpfile failed")) {
    fputs("From tmpfile.\n", made);
    char line[32] = {};
    checks.check((fseek(made, 0, SEEK_SET) == 0) && fgets(line, sizeof(line), made) &&
                     (strcmp(line, "From tmpfile.\n") == 0),
                 "tmpfile did not read back what was written");
    fclose(made);
  }
}

// The pages of this process's pagesets, wherever they are mapped, or zero if it cannot say.
uint64_t pagesetCharge() {
  ProcessMemoryInfo info = {};
  if (base::processMemoryInfo(kCurrentProcess, &info) != SystemCallError::kSuccess) {
    return 0;
  }
  return info.pagesetPages + info.pagesetCompressedPages;
}

// A file in /tmp is charged to the program that made it, so filling /tmp is what that program's
// page limit and the out-of-memory killer count, and removing the file lets go of the charge. A
// file charged to TmpFs would add nothing here.
//
// Other threads of this process may make or drop pagesets meanwhile, so this is tried up to three
// times, and one attempt that sees the file's pages come and go is enough.
void charged(Checks &checks) {
  constexpr size_t kPages = 64;
  constexpr int kAttempts = 3;
  auto path = in("charged");
  auto counted = false;
  for (int attempt = 0; (attempt < kAttempts) && !counted; ++attempt) {
    auto before = pagesetCharge();
    auto descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (!checks.check(descriptor >= 0, "creating a file to fill failed")) {
      return;
    }
    checks.check(writeAll(descriptor, std::string(kPages * kPageSize, 'c')),
                 "filling a file failed");
    close(descriptor);
    auto filled = pagesetCharge();
    checks.check(unlink(path.c_str()) == 0, "removing a filled file failed");
    auto removed = pagesetCharge();

    counted = (filled >= before + kPages) && (removed + kPages <= filled);
    if (!counted) {
      desktop::base::logInfo("Attempt %d: the charge went from %llu to %llu page(s) with a "
                             "%zu-page file in /tmp, and to %llu once it was removed.",
                             attempt + 1, static_cast<unsigned long long>(before),
                             static_cast<unsigned long long>(filled), kPages,
                             static_cast<unsigned long long>(removed));
    }
  }
  checks.check(counted, "a file in /tmp was not charged to the program that made it");
}

// Two mappings of one file share its pages: a store through mmap is what a later read finds.
void sharedMapping(Checks &checks) {
  auto path = in("mapped");
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR, 0644);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }

  checks.check(ftruncate(descriptor, kPageSize) == 0, "sizing a file failed");
  auto *at = mmap(nullptr, kPageSize, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
  if (checks.check(at != MAP_FAILED, "mapping a file failed")) {
    memcpy(at, "Stored through a mapping.", 25);
    munmap(at, kPageSize);
  }
  close(descriptor);

  checks.check(contents(path).starts_with("Stored through a mapping."),
               "a store through a shared mapping was not read back");
  unlink(path.c_str());
}

void directories(Checks &checks) {
  auto directory = in("directory");
  checks.check(mkdir(directory.c_str(), 0755) == 0, "making a directory failed");

  auto inner = directory + "/inner";
  auto descriptor = open(inner.c_str(), O_CREAT | O_WRONLY, 0644);
  checks.check(descriptor >= 0, "creating a file in a directory failed");
  close(descriptor);

  errno = 0;
  checks.check((rmdir(directory.c_str()) != 0) && (errno == ENOTEMPTY),
               "removing a directory holding a file did not fail with ENOTEMPTY");
  checks.check(unlink(inner.c_str()) == 0, "removing a file in a directory failed");
  checks.check(rmdir(directory.c_str()) == 0, "removing an empty directory failed");
}
} // namespace
} // namespace desktop::temporary_test

int useTemporaryFiles() {
  using namespace desktop::temporary_test;
  Checks checks;

  struct stat temporary = {};
  struct stat system = {};
  checks.check((stat("/tmp", &temporary) == 0) && S_ISDIR(temporary.st_mode),
               "/tmp is not a directory");
  checks.check((stat("/Desktop", &system) == 0) && (temporary.st_dev != system.st_dev),
               "/tmp is not a mount of its own");
  if (!checks.check(mkdir(kRoot, 0755) == 0, "making the test's directory failed")) {
    return checks.failures;
  }

  space(checks);
  names(checks);
  truncation(checks);
  removedWhileOpen(checks);
  charged(checks);
  sharedMapping(checks);
  directories(checks);

  checks.check(namesIn(kRoot).empty(), "the test left something behind");
  checks.check(rmdir(kRoot) == 0, "removing the test's directory failed");
  return checks.failures;
}
