/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <vector>

// Removing a file on a volume while something has it open, as POSIX unlink has it: whoever holds
// the file keeps reading and writing it, a new file can take the name, and the space comes back
// once the last holder goes. See services/files.md#removing-open-files.
namespace desktop::removed_test {
namespace {

constexpr size_t kPageSize = 0x1000;

// Large enough that its space shows in statvfs on either format, whatever the cluster size.
constexpr size_t kLength = 256 * 1024 + 100;

struct Checks {
  const std::string &root;
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Removed files on %s: %s (errno %d).", root.c_str(), message, errno);
      ++failures;
    }
    return okay;
  }
};

unsigned char patternAt(size_t at) {
  return static_cast<unsigned char>((at * 13 + at / 4096) & 0xff);
}

uint64_t freeBytes(const std::string &path) {
  struct statvfs space = {};
  if (statvfs(path.c_str(), &space)) {
    return 0;
  }
  return static_cast<uint64_t>(space.f_bavail) * space.f_frsize;
}

bool writeAll(int descriptor, const void *bytes, size_t length, off_t at) {
  return pwrite(descriptor, bytes, length, at) == static_cast<ssize_t>(length);
}

bool holdsPattern(int descriptor, size_t length) {
  std::vector<unsigned char> read(length);
  if (pread(descriptor, read.data(), length, 0) != static_cast<ssize_t>(length)) {
    return false;
  }
  for (size_t at = 0; at < length; ++at) {
    if (read[at] != patternAt(at)) {
      return false;
    }
  }
  return true;
}

int createWithPattern(const std::string &path, size_t length) {
  unlink(path.c_str());
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
  if (descriptor < 0) {
    return -1;
  }

  std::vector<unsigned char> bytes(length);
  for (size_t at = 0; at < length; ++at) {
    bytes[at] = patternAt(at);
  }
  if (!writeAll(descriptor, bytes.data(), length, 0) || fsync(descriptor)) {
    close(descriptor);
    return -1;
  }
  return descriptor;
}

std::string contentsOf(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return {};
  }
  char buffer[64] = {};
  auto read = pread(descriptor, buffer, sizeof(buffer) - 1, 0);
  close(descriptor);
  return (read > 0) ? std::string(buffer, static_cast<size_t>(read)) : std::string();
}

// Whether the volume's free space reaches `wanted` within a few seconds. A removed file is freed
// once its last holder goes, which the file system learns asynchronously, and desktopfs makes freed
// blocks usable at its next commit, which an fsync on the same volume starts.
bool spaceReaches(const std::string &root, uint64_t wanted) {
  auto probe = root + "/removed-probe";
  auto descriptor = open(probe.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
  auto reached = false;
  for (int attempt = 0; (attempt < 100) && !reached; ++attempt) {
    if (descriptor >= 0) {
      (void)writeAll(descriptor, "x", 1, 0);
      (void)fsync(descriptor);
    }
    reached = freeBytes(root) >= wanted;
    if (!reached) {
      timespec pause = {0, 20 * 1000 * 1000};
      nanosleep(&pause, nullptr);
    }
  }

  if (descriptor >= 0) {
    close(descriptor);
  }
  unlink(probe.c_str());
  return reached;
}

// An open descriptor keeps a removed file: it reads what was written, writes and grows it, and the
// name is free for a new file meanwhile. Its space comes back when the descriptor closes.
void throughDescriptor(Checks &checks) {
  auto path = checks.root + "/removed-open.bin";
  auto descriptor = createWithPattern(path, kLength);
  if (!checks.check(descriptor >= 0, "creating a file failed")) {
    return;
  }
  auto held = freeBytes(checks.root);

  checks.check(unlink(path.c_str()) == 0, "removing an open file failed");
  struct stat gone = {};
  checks.check((stat(path.c_str(), &gone) != 0) && (errno == ENOENT),
               "a removed name could still be found");

  checks.check(holdsPattern(descriptor, kLength), "a removed file read back wrongly");

  // Written and grown after removal, and written back.
  const char *more = "Written after the name went.";
  auto moreLength = strlen(more);
  checks.check(writeAll(descriptor, more, moreLength, kLength), "writing a removed file failed");
  checks.check(fsync(descriptor) == 0, "writing a removed file back failed");
  char read[64] = {};
  checks.check((pread(descriptor, read, moreLength, kLength) == static_cast<ssize_t>(moreLength)) &&
                   (memcmp(read, more, moreLength) == 0),
               "what was written to a removed file did not read back");
  struct stat described = {};
  checks.check((fstat(descriptor, &described) == 0) &&
                   (described.st_size == static_cast<off_t>(kLength + moreLength)),
               "a removed file did not grow");

  // The space is still the file's after a commit.
  checks.check(freeBytes(checks.root) < held + kLength / 2,
               "a removed file's space was freed while it was open");

  // A new file can take the name, and is a different file.
  auto replacement = open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0644);
  if (checks.check(replacement >= 0, "a removed open file's name could not be used again")) {
    checks.check(writeAll(replacement, "new", 3, 0), "writing the new file failed");
    struct stat fresh = {};
    checks.check((fstat(replacement, &fresh) == 0) && (fresh.st_size == 3),
                 "the new file took on the removed file's length");
    close(replacement);
    checks.check(holdsPattern(descriptor, kLength),
                 "making a file of the same name changed the removed one");
    unlink(path.c_str());
  }

  checks.check(close(descriptor) == 0, "closing a removed file failed");
  checks.check(spaceReaches(checks.root, held + kLength / 2),
               "a removed file's space did not come back once it was closed");
}

// A mapping keeps a removed file after its descriptor closes, until it is unmapped.
void throughMapping(Checks &checks) {
  auto path = checks.root + "/removed-mapped.bin";
  auto descriptor = createWithPattern(path, kLength);
  if (!checks.check(descriptor >= 0, "creating a file to map failed")) {
    return;
  }

  auto *mapped =
      static_cast<unsigned char *>(mmap(nullptr, kLength, PROT_READ, MAP_SHARED, descriptor, 0));
  close(descriptor);
  if (!checks.check(mapped != MAP_FAILED, "mapping a file failed")) {
    unlink(path.c_str());
    return;
  }

  auto held = freeBytes(checks.root);
  checks.check(unlink(path.c_str()) == 0, "removing a mapped file failed");

  auto intact = true;
  for (size_t at = 0; at < kLength; at += kPageSize / 4) {
    intact = intact && (mapped[at] == patternAt(at));
  }
  checks.check(intact, "a removed file's mapping read back wrongly");

  munmap(mapped, kLength);
  checks.check(spaceReaches(checks.root, held + kLength / 2),
               "a removed file's space did not come back once it was unmapped");
}

// Renaming over a file someone has open replaces the name, and the holder keeps the old file, which
// is how a program saves a file safely.
void replacedByRename(Checks &checks) {
  auto target = checks.root + "/removed-target.txt";
  auto replacement = checks.root + "/removed-replacement.txt";

  auto writeFile = [](const std::string &path, const char *text) {
    unlink(path.c_str());
    auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    auto ok = (descriptor >= 0) && writeAll(descriptor, text, strlen(text), 0);
    if (descriptor >= 0) {
      ok = (close(descriptor) == 0) && ok;
    }
    return ok;
  };

  if (!checks.check(writeFile(target, "The old contents."), "writing a file failed")) {
    return;
  }

  auto reader = open(target.c_str(), O_RDONLY);
  checks.check(reader >= 0, "opening a file failed");
  checks.check(writeFile(replacement, "The new contents."), "writing its replacement failed");
  checks.check(rename(replacement.c_str(), target.c_str()) == 0,
               "renaming over an open file failed");

  if (reader >= 0) {
    char read[32] = {};
    checks.check((pread(reader, read, sizeof(read) - 1, 0) > 0) &&
                     (strcmp(read, "The old contents.") == 0),
                 "a file renamed over lost its contents for whoever had it open");
    close(reader);
  }

  checks.check(contentsOf(target) == "The new contents.",
               "the name did not lead to the file renamed onto it");
  unlink(target.c_str());
}
} // namespace

int keepsRemovedFiles(const std::string &root) {
  Checks checks{root};
  throughDescriptor(checks);
  throughMapping(checks);
  replacedByRename(checks);
  return checks.failures;
}
} // namespace desktop::removed_test
