/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "children.h"

// One file open several times, by this process and a child: what one description writes, the others
// read, and the length they report follows it. See
// services/files.md#libc-descriptors-and-concurrency.
namespace desktop::shared_files_test {
namespace {

constexpr const char *kAppended = "appended by the child\n";

struct Checks {
  const std::string &root;
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Shared files on %s: %s (errno %d).", root.c_str(), message, errno);
      ++failures;
    }
    return okay;
  }
};

off_t lengthOf(int descriptor) {
  struct stat info = {};
  return fstat(descriptor, &info) ? -1 : info.st_size;
}

// Two descriptors in this process: a reader opened before a writer grows and then shrinks the file.
void sharesLength(Checks &checks, const std::string &path) {
  auto writer = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(writer >= 0, "creating the file failed");
  checks.check(write(writer, "first", 5) == 5, "the first write failed");

  auto reader = open(path.c_str(), O_RDONLY);
  checks.check(reader >= 0, "opening the file again failed");
  checks.check(lengthOf(reader) == 5, "the reader did not see the first write's length");

  // Past the end of the reader's mapping, which has to be made again to reach it.
  constexpr size_t kGrown = 3 * 4096 + 7;
  char block[kGrown];
  memset(block, 'g', sizeof(block));
  checks.check(pwrite(writer, block, sizeof(block), 5) == static_cast<ssize_t>(sizeof(block)),
               "growing the file failed");

  checks.check(lengthOf(reader) == static_cast<off_t>(5 + kGrown),
               "the reader's fstat missed the growth");
  char got[16] = {};
  checks.check(pread(reader, got, sizeof(got), static_cast<off_t>(5 + kGrown - sizeof(got))) ==
                   sizeof(got),
               "reading the grown part failed");
  checks.check(!memcmp(got, block, sizeof(got)), "the grown part read back wrong");
  checks.check(lseek(reader, 0, SEEK_END) == static_cast<off_t>(5 + kGrown),
               "SEEK_END on the reader missed the growth");

  // A read reaching the end the reader knew of finds the bytes past it.
  checks.check(ftruncate(writer, 5) == 0, "shrinking the file failed");
  checks.check(lengthOf(reader) == 5, "the reader's fstat missed the shrink");
  checks.check(pwrite(writer, "-more", 5, 5) == 5, "writing past the shrink failed");
  checks.check(lseek(reader, 0, SEEK_SET) == 0, "rewinding the reader failed");
  char all[16] = {};
  checks.check(read(reader, all, sizeof(all)) == 10, "the reader's read missed the new end");
  checks.check(!memcmp(all, "first-more", 10), "the reader read the wrong bytes");

  close(reader);
  close(writer);
}

// A child appends to a file this process already has open, through O_APPEND, so the child's
// write lands at the end this process made too.
void sharesWithChild(Checks &checks, const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(descriptor >= 0, "creating the file for the child failed");
  checks.check(write(descriptor, "parent\n", 7) == 7, "writing before the child failed");

  auto argument = std::string("--shared-files=append:") + path;
  checks.failures += runTestSuiteChild(argument.c_str(), 0, {}, {});

  auto expected = std::string("parent\n") + kAppended;
  checks.check(lengthOf(descriptor) == static_cast<off_t>(expected.size()),
               "fstat missed the child's append");

  char got[64] = {};
  checks.check(pread(descriptor, got, sizeof(got), 0) == static_cast<ssize_t>(expected.size()),
               "reading the child's append failed");
  checks.check(expected == got, "the child's append read back wrong");

  // Another description's append goes after the child's.
  auto appender = open(path.c_str(), O_WRONLY | O_APPEND);
  checks.check(appender >= 0, "opening for append failed");
  checks.check(write(appender, "end\n", 4) == 4, "appending after the child failed");
  checks.check(lengthOf(descriptor) == static_cast<off_t>(expected.size() + 4),
               "the append did not land at the end the child made");
  close(appender);

  close(descriptor);
}
} // namespace

int sharesFiles(const std::string &root) {
  Checks checks{root};
  auto path = root + "/shared-files.txt";

  sharesLength(checks, path);
  sharesWithChild(checks, path);

  checks.check(unlink(path.c_str()) == 0, "removing the file failed");
  return checks.failures;
}

// The child's half: `request` is what follows --shared-files=.
int sharedFilesChild(const char *request) {
  constexpr const char kAppend[] = "append:";
  if (!strncmp(request, kAppend, sizeof(kAppend) - 1)) {
    auto descriptor = open(request + sizeof(kAppend) - 1, O_WRONLY | O_APPEND);
    if (descriptor < 0) {
      return 1;
    }
    auto length = static_cast<ssize_t>(strlen(kAppended));
    auto wrote = write(descriptor, kAppended, static_cast<size_t>(length));
    return ((wrote == length) && !close(descriptor)) ? 0 : 1;
  }
  return 2;
}
} // namespace desktop::shared_files_test
