/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/pathwatch.h>
#include <base/rpc/client.h>
#include <base/system/object.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/state.h>
#include <memory>
#include <poll.h>
#include <set>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "children.h"

// One file open several times, by this process and a child: what one description writes, the others
// read, and the length they report follows it, and a write survives another's shortening the file;
// the byte-range locks each process takes, which the other runs into; and holes punched in it. See
// services/files.md#libc-descriptors-and-concurrency, services/files.md#byte-range-locks and
// services/files.md#holes.
namespace desktop::shared_files_test {
namespace {

constexpr const char *kAppended = "appended by the child\n";

// How long either side waits for the other before giving up, so a lost wake fails the check rather
// than hanging the suite.
constexpr int kPatienceMilliseconds = 30000;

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

  // Shortened by the writer, the file reads to its new end through the reader, within the length
  // the reader last knew, before anything asks for it.
  checks.check(ftruncate(writer, 5) == 0, "shrinking the file failed");
  char shortened[16] = {};
  checks.check(lseek(reader, 0, SEEK_SET) == 0, "rewinding the reader failed");
  checks.check(read(reader, shortened, sizeof(shortened)) == 5,
               "the reader read past the end another description cut the file at");
  checks.check(pread(reader, shortened, sizeof(shortened), 5) == 0,
               "the reader's pread past the new end found bytes");
  checks.check(lengthOf(reader) == 5, "the reader's fstat missed the shrink");

  // A read reaching the end the reader knew of finds the bytes past it.
  checks.check(pwrite(writer, "-more", 5, 5) == 5, "writing past the shrink failed");
  checks.check(lseek(reader, 0, SEEK_SET) == 0, "rewinding the reader failed");
  char all[16] = {};
  checks.check(read(reader, all, sizeof(all)) == 10, "the reader's read missed the new end");
  checks.check(!memcmp(all, "first-more", 10), "the reader read the wrong bytes");

  close(reader);
  close(writer);
}

uint64_t milliseconds() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000 + static_cast<uint64_t>(time.tv_nsec) / 1000000;
}

// Waits for a name to exist, which is how the two processes tell each other where they are.
bool appears(const std::string &path) {
  auto until = milliseconds() + kPatienceMilliseconds;
  while (access(path.c_str(), F_OK)) {
    if (milliseconds() > until) {
      return false;
    }
    usleep(5000);
  }
  return true;
}

// posix_fallocate: the range is the file's, reading as zeroes, through every description; a range
// inside the file changes nothing; and more than the volume has free is refused, leaving the
// length.
void preallocates(Checks &checks, const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(descriptor >= 0, "creating the file to preallocate failed");
  auto reader = open(path.c_str(), O_RDONLY);

  constexpr off_t kLength = 3 * 4096 + 100;
  checks.check(write(descriptor, "abc", 3) == 3, "writing before preallocating failed");
  checks.check(!posix_fallocate(descriptor, 10, kLength - 10), "preallocating failed");
  checks.check((lengthOf(descriptor) == kLength) && (lengthOf(reader) == kLength),
               "preallocating left the wrong length");

  char contents[kLength] = {};
  checks.check((pread(reader, contents, sizeof(contents), 0) == kLength) &&
                   !memcmp(contents, "abc", 3) && (contents[3] == 0) &&
                   (contents[kLength - 1] == 0),
               "the preallocated range did not read as zeroes after what was written");

  checks.check(!posix_fallocate(descriptor, 0, 100), "preallocating within the file failed");
  checks.check(lengthOf(descriptor) == kLength, "preallocating within the file changed its length");
  checks.check(pwrite(descriptor, "z", 1, kLength - 1) == 1, "writing into the range failed");

  checks.check(posix_fallocate(reader, 0, kLength + 1) == EBADF,
               "preallocating through a read-only descriptor was not EBADF");
  checks.check(posix_fallocate(descriptor, 0, 0) == EINVAL, "a zero length was not EINVAL");
  checks.check(posix_fallocate(descriptor, -1, 1) == EINVAL, "a negative offset was not EINVAL");

  int ends[2] = {-1, -1};
  if (checks.check(!pipe(ends), "making a pipe failed")) {
    checks.check(posix_fallocate(ends[1], 0, 1) == ESPIPE, "preallocating a pipe was not ESPIPE");
    close(ends[0]);
    close(ends[1]);
  }

  // A file is at most what a write can reach, so on a volume with more free than that the refusal
  // is EFBIG and says nothing about space. statvfs counts what the last commit freed, and growing
  // commits before it refuses, so the volume is committed first: otherwise what earlier tests freed
  // since would make room past what it reports.
  sync();
  struct statvfs volume = {};
  if (checks.check(!fstatvfs(descriptor, &volume), "measuring the volume failed")) {
    auto free = static_cast<uint64_t>(volume.f_bavail) * volume.f_frsize;
    if (free + kLength + (1 << 20) < 0xffffffffull) {
      checks.check(posix_fallocate(descriptor, kLength, static_cast<off_t>(free + (1 << 20))) ==
                       ENOSPC,
                   "preallocating more than the volume has free was not ENOSPC");
      checks.check(lengthOf(descriptor) == kLength, "a refused preallocation changed the length");
    }
  }

  close(reader);
  close(descriptor);
}

// Reads `from` into `output` until it holds `text`, waiting at most kPatienceMilliseconds for each
// piece. Whether it arrived.
bool readUntil(int from, std::string &output, const char *text) {
  while (output.find(text) == std::string::npos) {
    pollfd watched{from, POLLIN, 0};
    char buffer[256];
    ssize_t got = 0;
    if ((poll(&watched, 1, kPatienceMilliseconds) != 1) ||
        ((got = read(from, buffer, sizeof(buffer))) <= 0)) {
      return false;
    }
    output.append(buffer, static_cast<size_t>(got));
  }
  return true;
}

// `tail -f` follows a file another description appends to, printing each append once the writer's
// close writes it back and its directory reports it. See ports/toybox/portability.c.
void followsFile(Checks &checks, const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  checks.check((descriptor >= 0) && (write(descriptor, "first\n", 6) == 6) && !close(descriptor),
               "writing the file to follow failed");

  int ends[2];
  if (!checks.check(!pipe(ends), "making a pipe for tail failed")) {
    return;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
  const char *arguments[] = {"tail", "-f", path.c_str(), nullptr};
  pid_t child = 0;
  auto error = posix_spawn(&child, "/Desktop/Tools/toybox", &actions, nullptr,
                           const_cast<char *const *>(arguments), nullptr);
  posix_spawn_file_actions_destroy(&actions);
  close(ends[1]);
  if (!checks.check(!error, "starting tail -f failed")) {
    close(ends[0]);
    return;
  }

  std::string output;
  checks.check(readUntil(ends[0], output, "first\n"), "tail -f did not print the file");
  descriptor = open(path.c_str(), O_WRONLY | O_APPEND);
  checks.check((descriptor >= 0) && (write(descriptor, "second\n", 7) == 7) && !close(descriptor),
               "appending to the followed file failed");
  checks.check(readUntil(ends[0], output, "second\n"), "tail -f did not print an append");
  checks.check(output == "first\nsecond\n", "tail -f printed something else");

  kill(child, SIGKILL);
  int status = 0;
  checks.check(waitpid(child, &status, 0) == child, "collecting tail -f failed");
  close(ends[0]);
}

// Follows `path` with vfs::PathWatch on an executor of its own thread, counting its calls.
class Follower {
public:
  explicit Follower(const std::string &path) : runner_([this] { executor_.run(); }) {
    executor_.post([this, path] {
      watch_ = std::make_unique<desktop::vfs::PathWatch>(executor_, path, [this] { ++calls; });
    });
  }

  ~Follower() {
    executor_.post([this] {
      watch_.reset();
      executor_.stop();
    });
    runner_.join();
  }

  // Waits up to `milliseconds` for the count to reach `wanted`. Whether it did.
  bool reaches(unsigned wanted, int milliseconds) const {
    for (int waited = 0; (calls < wanted) && (waited < milliseconds); waited += 10) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return calls >= wanted;
  }

  std::atomic<unsigned> calls{0};

private:
  desktop::base::Executor executor_;
  std::unique_ptr<desktop::vfs::PathWatch> watch_;
  std::thread runner_;
};

// A write that grows a file is reported once its bytes are stored and shown, while its writer keeps
// the file open, and growth by posix_fallocate at once. See services/files.md#watching-directories.
void reportsGrowth(Checks &checks, const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  checks.check((descriptor >= 0) && !close(descriptor), "making the file to watch failed");

  Follower follower(path);
  checks.check(follower.reaches(1, kPatienceMilliseconds), "the watch never began");

  descriptor = open(path.c_str(), O_WRONLY | O_APPEND);
  checks.check((descriptor >= 0) && (write(descriptor, "first\n", 6) == 6),
               "writing the watched file failed");
  checks.check(follower.reaches(2, kPatienceMilliseconds),
               "a write that grew a file kept open was not reported");

  char shown[8] = {};
  auto reader = open(path.c_str(), O_RDONLY);
  checks.check((reader >= 0) && (read(reader, shown, sizeof(shown)) == 6) &&
                   !memcmp(shown, "first\n", 6),
               "another description was not shown a reported write");
  close(reader);
  close(descriptor);

  // Closing may report again, as writeback does; what it reports is waited out first.
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  auto reported = follower.calls + 1;
  descriptor = open(path.c_str(), O_WRONLY);
  checks.check((descriptor >= 0) && !posix_fallocate(descriptor, 0, 0x2000),
               "preallocating the watched file failed");
  checks.check(follower.reaches(reported, kPatienceMilliseconds),
               "growth by posix_fallocate was not reported");
  close(descriptor);
}

// What write() does with a range File.allocate held, step by step, so the order is fixed: once the
// writer stores the range's generation in the page that came with it, another channel asking is
// shown the range, before any File.reported has the file system look, and the published length
// counts it as pending until then. See File.allocate in services/filesystem.capnp.
void reportsInPage(Checks &checks, const std::string &path) {
  constexpr size_t kStatePage = 4096;
  auto made = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  checks.check((made >= 0) && !close(made), "making the file to report in failed");

  desktop::base::Channel rootChannel;
  uint64_t device = 0;
  if (!checks.check(desktop::vfs::openRoot(rootChannel, device) ==
                        desktop::SystemCallError::kSuccess,
                    "opening a root failed")) {
    return;
  }
  desktop::base::rpc::Client rootTransport(std::move(rootChannel),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  auto writing = desktop::vfs::openPath(root, path, device);
  auto reading = desktop::vfs::openPath(root, path, device);
  if (!checks.check(writing.ok() && writing.file.valid() && reading.ok() && reading.file.valid(),
                    "opening two channels to the file failed")) {
    return;
  }
  desktop::base::rpc::Client writerTransport(std::move(writing.file),
                                             desktop::rpc::File::kInterfaceId);
  desktop::base::rpc::Client readerTransport(std::move(reading.file),
                                             desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client writer(writerTransport);
  desktop::rpc::File::Client reader(readerTransport);

  // The writer's pages, and the length published to the reader.
  auto placed = writer.mapRequest().send().wait();
  auto described = reader.mapRequest().send().wait();
  if (!checks.check(placed.ok() && described.ok() && described.handles.state.valid(),
                    "mapping the file failed")) {
    return;
  }
  desktop::base::Pageset pages(placed.handles.pages.release());
  auto window = placed.results().getOffset();
  desktop::base::Pageset statePages(described.handles.state.release());
  auto stateMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kStatePage);
  const auto *state = reinterpret_cast<const desktop::filesystem::FileState *>(
      stateMapping.map(statePages, kStatePage, desktop::MemoryPermissions::kRead,
                       desktop::MemoryCache::kWriteBack, 0, stateMapping.start()));

  auto request = writer.allocateRequest();
  request.setOffset(0);
  request.setLength(5);
  request.setStore(true);
  auto allocated = request.send().wait();
  if (!checks.check(allocated.ok() && allocated.results().getHeld() &&
                        allocated.results().getGeneration() && allocated.handles.reports.valid(),
                    "allocating a range to store gave no generation and page to report in")) {
    return;
  }
  auto generation = allocated.results().getGeneration();
  desktop::base::Pageset reportPages(allocated.handles.reports.release());
  auto reportMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kStatePage);
  auto *reported = reinterpret_cast<std::atomic<uint64_t> *>(
      reportMapping.map(reportPages, kStatePage, desktop::MemoryPermissions::kReadWrite,
                        desktop::MemoryCache::kWriteBack, 0, reportMapping.start()));

  size_t copied = 5;
  checks.check((desktop::base::pagesetWrite(pages.handle(), window, "store", &copied) ==
                desktop::SystemCallError::kSuccess) &&
                   (copied == 5),
               "storing into the range failed");

  // Stored but not reported: nothing is shown, and the published length says a range is held.
  uint64_t size = 0;
  uint64_t modified = 0;
  uint64_t pending = 0;
  uint64_t taken = 0;
  state->read(size, modified, pending, taken);
  checks.check(!size && (pending == 1), "a held range was not published as pending");
  auto asked = reader.infoRequest().send().wait();
  checks.check(asked.ok() && !asked.results().getSize(),
               "a range was shown before it was reported stored");

  // Reported in the page alone: the reader asking is shown it, and the page then counts nothing.
  reported->store(generation, std::memory_order_release);
  asked = reader.infoRequest().send().wait();
  checks.check(asked.ok() && (asked.results().getSize() == 5),
               "a range reported stored in the page was not shown to a channel asking");
  state->read(size, modified, pending, taken);
  checks.check((size == 5) && !pending, "a range reported stored was still published as pending");
}

// File.punchHole on pages written back and pages not yet, and on the part of the last page past the
// file's end: they read as zeroes, the rest and the length stay. A file system that stores no holes
// answers kNoCall and changes nothing. See services/files.md#holes.
void punchesHoles(Checks &checks, const std::string &path, bool holes) {
  constexpr size_t kPage = 4096;
  constexpr size_t kPages = 16;
  constexpr size_t kTail = 100;
  constexpr size_t kSize = kPages * kPage + kTail;
  auto patterned = [](size_t page) { return static_cast<char>('a' + page); };

  auto file = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (!checks.check(file >= 0, "creating the file to punch failed")) {
    return;
  }
  std::vector<char> wanted(kSize);
  for (size_t at = 0; at < kSize; ++at) {
    wanted[at] = patterned(at / kPage);
  }
  checks.check(pwrite(file, wanted.data(), kSize, 0) == static_cast<ssize_t>(kSize),
               "writing the file to punch failed");
  checks.check(fsync(file) == 0, "writing the file back failed");

  // Pages 5 and 6 changed again and not written back, inside the first hole; page 12 outside.
  for (auto page : {size_t{5}, size_t{6}, size_t{12}}) {
    std::fill_n(wanted.begin() + static_cast<ptrdiff_t>(page * kPage), kPage, 'Z');
    checks.check(pwrite(file, wanted.data() + page * kPage, kPage,
                        static_cast<off_t>(page * kPage)) == static_cast<ssize_t>(kPage),
                 "changing a page before punching failed");
  }

  desktop::base::Channel rootChannel;
  uint64_t device = 0;
  if (!checks.check(desktop::vfs::openRoot(rootChannel, device) ==
                        desktop::SystemCallError::kSuccess,
                    "opening a root failed")) {
    close(file);
    return;
  }
  desktop::base::rpc::Client rootTransport(std::move(rootChannel),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  auto opened = desktop::vfs::openPath(root, path, device);
  if (!checks.check(opened.ok() && opened.file.valid(), "opening a channel to the file failed")) {
    close(file);
    return;
  }
  desktop::base::rpc::Client transport(std::move(opened.file), desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client channel(transport);
  auto punch = [&](uint64_t offset, uint64_t length) {
    auto request = channel.punchHoleRequest();
    request.setOffset(offset);
    request.setLength(length);
    auto done = request.send().wait();
    return done.ok() ? desktop::SystemCallError::kSuccess : done.status();
  };

  auto expected = holes ? desktop::SystemCallError::kSuccess : desktop::SystemCallError::kNoCall;
  checks.check(punch(4 * kPage, 4 * kPage) == expected, "punching pages 4 to 7 failed");
  checks.check(punch(kPages * kPage, 2 * kPage) == expected, "punching the last page failed");
  if (holes) {
    checks.check(punch(kPage + 1, kPage) == desktop::SystemCallError::kInvalid,
                 "a hole not of whole pages was not refused");
    std::fill_n(wanted.begin() + static_cast<ptrdiff_t>(4 * kPage), 4 * kPage, 0);
    std::fill_n(wanted.begin() + static_cast<ptrdiff_t>(kPages * kPage), kTail, 0);
  }

  checks.check(lengthOf(file) == static_cast<off_t>(kSize), "punching changed the length");
  std::vector<char> got(kSize);
  checks.check(pread(file, got.data(), kSize, 0) == static_cast<ssize_t>(kSize),
               "reading the punched file failed");
  checks.check(got == wanted, "the punched file read back wrong");

  // Written over again, a hole takes the new bytes.
  checks.check(pwrite(file, "refilled", 8, static_cast<off_t>(5 * kPage)) == 8,
               "writing into the hole failed");
  checks.check(fsync(file) == 0, "writing the refilled hole back failed");
  std::copy_n("refilled", 8, wanted.begin() + static_cast<ptrdiff_t>(5 * kPage));
  checks.check(pread(file, got.data(), kSize, 0) == static_cast<ssize_t>(kSize) && got == wanted,
               "the refilled hole read back wrong");
  close(file);
}

// A file's length and what it takes, as its directory lists it, or -1 for both if it does not.
struct Listed {
  int64_t size = -1, allocated = -1;
};
Listed listed(const std::string &path) {
  desktop::base::Channel rootChannel;
  uint64_t device = 0;
  if (desktop::vfs::openRoot(rootChannel, device) != desktop::SystemCallError::kSuccess) {
    return {};
  }
  desktop::base::rpc::Client rootTransport(std::move(rootChannel),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  auto slash = path.rfind('/');
  auto opened = desktop::vfs::openPath(root, path.substr(0, slash), device);
  if (!opened.ok() || !opened.directory.valid()) {
    return {};
  }
  desktop::base::rpc::Client transport(std::move(opened.directory),
                                       desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client directory(transport);
  auto name = path.substr(slash + 1);
  for (uint32_t cursor = 0;;) {
    auto request = directory.listRequest();
    request.setCursor(cursor);
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return {};
    }
    for (auto entry : answer.results().getEntries()) {
      if (name == entry.getName().cStr()) {
        return {static_cast<int64_t>(entry.getSize()), static_cast<int64_t>(entry.getAllocated())};
      }
    }
    if (!answer.results().getMore()) {
      return {};
    }
    cursor = answer.results().getNext();
  }
}

// A directory made after another was removed may be given its number. It lists the length of what
// is written in it, as the first did.
void listsUnderReusedNumber(Checks &checks, const std::string &directory) {
  const auto path = directory + "/written.txt";
  std::set<ino_t> numbers;
  for (int tries = 0; tries < 64; ++tries) {
    struct stat made{};
    if (!checks.check(!mkdir(directory.c_str(), 0755) && !stat(directory.c_str(), &made),
                      "making a directory failed")) {
      return;
    }
    auto file = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    checks.check(listed(path).size == 0, "a file just made is not listed as empty");
    checks.check(write(file, "hello there", 11) == 11 && !close(file), "writing a file failed");
    bool right =
        checks.check(listed(path).size == 11, "a file written is listed with another length");
    checks.check(!unlink(path.c_str()) && !rmdir(directory.c_str()), "removing a directory failed");
    if (!right || !numbers.insert(made.st_ino).second) {
      return;
    }
  }
}

// st_blocks counts what a file takes: at least its bytes, and on a volume that counts holes, none
// of a length grown past them, what shortening it gave back, and a block written into a hole once
// it is written back. fstat, stat and the directory's listing agree. See
// services/files.md#allocated-size.
void countsBlocks(Checks &checks, const std::string &path, bool countsHoles) {
  constexpr off_t kWritten = 64 * 1024;
  constexpr off_t kGrown = off_t{1} << 30;
  constexpr off_t kBlock = 4096;
  auto taken = [&](int descriptor, const char *what) -> off_t {
    struct stat opened{};
    struct stat named{};
    if (!checks.check(!fstat(descriptor, &opened) && !stat(path.c_str(), &named), what)) {
      return -1;
    }
    auto bytes = static_cast<off_t>(opened.st_blocks) * 512;
    checks.check(named.st_blocks == opened.st_blocks, "stat and fstat counted blocks apart");
    checks.check(listed(path).allocated == static_cast<int64_t>(bytes),
                 "the listing and fstat counted blocks apart");
    return bytes;
  };

  auto file = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (!checks.check(file >= 0, "creating the file to count failed")) {
    return;
  }
  std::vector<char> bytes(kWritten, 'b');
  checks.check((pwrite(file, bytes.data(), kWritten, 0) == kWritten) && !fsync(file),
               "writing the file to count failed");
  checks.check(taken(file, "measuring the written file failed") >= kWritten,
               "a written file took less than its length");
  if (!countsHoles) {
    close(file);
    return;
  }

  checks.check(!ftruncate(file, kGrown) && !fsync(file), "growing the file to count failed");
  checks.check(taken(file, "measuring the grown file failed") < 2 * kWritten,
               "growing a file counted the holes past its data");

  checks.check(!ftruncate(file, kWritten / 2) && !fsync(file), "shortening the file failed");
  checks.check(taken(file, "measuring the shortened file failed") <= kWritten / 2,
               "shortening a file did not give its blocks back");

  checks.check(!ftruncate(file, kGrown) &&
                   (pwrite(file, bytes.data(), kBlock, kGrown / 2) == kBlock) && !fsync(file),
               "writing into the hole failed");
  checks.check(taken(file, "measuring the filled hole failed") == kWritten / 2 + kBlock,
               "a block written into a hole was not counted");
  close(file);

  struct stat named{};
  checks.check(!stat(path.c_str(), &named) &&
                   (static_cast<off_t>(named.st_blocks) * 512 == kWritten / 2 + kBlock),
               "the count changed once the file was closed");
}

void touch(const std::string &path) { close(open(path.c_str(), O_CREAT | O_WRONLY, 0644)); }

int setLock(int descriptor, int command, short type, off_t start, off_t length) {
  struct flock request = {};
  request.l_type = type;
  request.l_whence = SEEK_SET;
  request.l_start = start;
  request.l_len = length;
  return fcntl(descriptor, command, &request);
}

// What F_GETLK says is in the way of `type` over a range: the request as it came back.
struct flock testLock(int descriptor, short type, off_t start, off_t length) {
  struct flock request = {};
  request.l_type = type;
  request.l_whence = SEEK_SET;
  request.l_start = start;
  request.l_len = length;
  if (fcntl(descriptor, F_GETLK, &request)) {
    request.l_type = -1;
  }
  return request;
}

// What one process's own locks do: they never get in its own way, and setting a range replaces what
// it held there.
void locksAlone(Checks &checks, const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(descriptor >= 0, "creating the file to lock failed");

  checks.check(!setLock(descriptor, F_SETLK, F_RDLCK, 0, 100), "a shared lock was refused");
  checks.check(!setLock(descriptor, F_SETLK, F_WRLCK, 50, 0), "upgrading part of it was refused");
  checks.check(testLock(descriptor, F_WRLCK, 0, 0).l_type == F_UNLCK,
               "the process's own locks were reported in its way");
  checks.check(!setLock(descriptor, F_SETLKW, F_UNLCK, 0, 0), "unlocking everything failed");
  checks.check(!lockf(descriptor, F_TLOCK, 10) && !lockf(descriptor, F_ULOCK, 10), "lockf failed");

  // The access a lock guards.
  auto reader = open(path.c_str(), O_RDONLY);
  errno = 0;
  checks.check((setLock(reader, F_SETLK, F_WRLCK, 0, 1) == -1) && (errno == EBADF),
               "an exclusive lock through a read-only descriptor was not EBADF");
  checks.check(!setLock(reader, F_SETLK, F_RDLCK, 0, 1), "a shared one through it was refused");
  close(reader);

  errno = 0;
  checks.check((setLock(descriptor, F_SETLK, F_WRLCK, -1, 1) == -1) && (errno == EINVAL),
               "a lock before the start of the file was not EINVAL");

  // A negative length is the bytes before the start.
  checks.check(!setLock(descriptor, F_SETLK, F_WRLCK, 10, -5), "a negative length was refused");
  close(descriptor);
}

// flock: a whole-file lock belongs to the open file description, so two in one process conflict,
// duplicates share one, and the process's fcntl locks are another owner again.
void locksDescriptions(Checks &checks, const std::string &path) {
  auto first = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  auto second = open(path.c_str(), O_RDONLY);
  checks.check((first >= 0) && (second >= 0), "opening the file to flock failed");

  checks.check(!flock(first, LOCK_EX | LOCK_NB), "an exclusive flock was refused");
  errno = 0;
  checks.check((flock(second, LOCK_SH | LOCK_NB) == -1) && (errno == EWOULDBLOCK),
               "another description's flock was not refused with EWOULDBLOCK");

  auto copy = dup(first);
  checks.check(!flock(copy, LOCK_UN), "unlocking through a duplicate failed");
  close(copy);
  checks.check(!flock(second, LOCK_EX | LOCK_NB),
               "an exclusive flock through a read-only descriptor was refused");
  checks.check(!flock(second, LOCK_SH | LOCK_NB), "changing a flock to shared was refused");
  checks.check(!flock(first, LOCK_SH | LOCK_NB), "a second shared flock was refused");
  errno = 0;
  checks.check((flock(first, LOCK_EX | LOCK_NB) == -1) && (errno == EWOULDBLOCK),
               "an exclusive flock beside a shared one was not refused");

  errno = 0;
  checks.check((setLock(first, F_SETLK, F_WRLCK, 0, 1) == -1) && (errno == EAGAIN),
               "an fcntl lock over another description's flock was not EAGAIN");
  checks.check(!flock(first, LOCK_UN), "unlocking the first flock failed");

  // Waits for the other description's lock, which goes when it closes.
  std::atomic<bool> granted = false;
  auto waited = 0;
  std::thread waiter([&] {
    waited = flock(first, LOCK_EX);
    granted = true;
  });
  usleep(100000);
  checks.check(!granted, "a blocking flock did not wait for the other description's");
  close(second);
  waiter.join();
  checks.check(!waited, "a blocking flock failed once the other description closed");

  errno = 0;
  checks.check((setLock(first, F_SETLK, F_RDLCK, 0, 0) == -1) && (errno == EAGAIN),
               "an fcntl lock over this process's own flock was not EAGAIN");
  checks.check(!flock(first, LOCK_UN), "unlocking the waited-for flock failed");
  checks.check(!setLock(first, F_SETLK, F_RDLCK, 0, 0), "an fcntl lock after flock was refused");
  checks.check(!setLock(first, F_SETLK, F_UNLCK, 0, 0), "unlocking the fcntl lock failed");

  errno = 0;
  checks.check((flock(first, LOCK_SH | LOCK_EX) == -1) && (errno == EINVAL),
               "a meaningless flock operation was not EINVAL");
  close(first);
}

// The child holds an exclusive lock on [0, 10) and a shared one on [20, 30) until told to go, and
// then exits holding them.
void locksBetweenProcesses(Checks &checks, const std::string &path) {
  auto ready = path + ".ready";
  auto release = path + ".release";
  unlink(ready.c_str());
  unlink(release.c_str());

  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(descriptor >= 0, "creating the file to share locks failed");

  auto argument = std::string("--shared-files=hold:") + path;
  checks.failures += runTestSuiteChild(argument.c_str(), 0, {}, [&](LaunchedChild &child) {
    desktop::ObjectInfo info = {};
    desktop::base::objectInfo(child.process, &info);
    auto process = static_cast<pid_t>(info.id);

    if (!checks.check(appears(ready), "the child never took its locks")) {
      touch(release);
      return 0;
    }

    auto found = testLock(descriptor, F_WRLCK, 5, 1);
    checks.check((found.l_type == F_WRLCK) && (found.l_start == 0) && (found.l_len == 10) &&
                     (found.l_pid == process),
                 "F_GETLK did not report the child's exclusive lock");
    checks.check(testLock(descriptor, F_RDLCK, 25, 1).l_type == F_UNLCK,
                 "the child's shared lock was reported in the way of a shared one");
    found = testLock(descriptor, F_WRLCK, 0, 0);
    checks.check((found.l_type == F_WRLCK) && (found.l_start == 0),
                 "F_GETLK did not report the first lock in the way");
    found = testLock(descriptor, F_WRLCK, 15, 0);
    checks.check((found.l_type == F_RDLCK) && (found.l_start == 20) && (found.l_len == 10),
                 "F_GETLK did not report the child's shared lock");

    errno = 0;
    checks.check((setLock(descriptor, F_SETLK, F_RDLCK, 5, 1) == -1) && (errno == EAGAIN),
                 "a shared lock over the child's exclusive one was not EAGAIN");
    checks.check(!setLock(descriptor, F_SETLK, F_RDLCK, 25, 1),
                 "a shared lock beside the child's was refused");
    errno = 0;
    checks.check((setLock(descriptor, F_SETLK, F_WRLCK, 25, 1) == -1) && (errno == EAGAIN),
                 "an upgrade past the child's shared lock was not EAGAIN");
    checks.check(!setLock(descriptor, F_SETLK, F_WRLCK, 40, 0),
                 "an exclusive lock past the child's was refused");

    // Waits for the child's exclusive lock, which goes when it exits.
    std::atomic<bool> granted = false;
    auto waited = 0;
    std::thread waiter([&] {
      waited = setLock(descriptor, F_SETLKW, F_WRLCK, 0, 10);
      granted = true;
    });
    usleep(100000);
    checks.check(!granted, "F_SETLKW did not wait for the child's lock");

    touch(release);
    waiter.join();
    checks.check(!waited, "F_SETLKW failed once the child had gone");
    return 0;
  });

  // Gone with the child, which never unlocked.
  checks.check(testLock(descriptor, F_WRLCK, 0, 0).l_type == F_UNLCK,
               "the child's locks outlived it, or this process's were reported");

  // Closing another descriptor on the file leaves this process's locks, and closing the last one
  // releases them. A second child tries to take the whole file each time.
  auto take = std::string("--shared-files=take:") + path;
  auto other = open(path.c_str(), O_RDONLY);
  close(other);
  checks.failures += runTestSuiteChild(take.c_str(), EAGAIN, {}, {});
  close(descriptor);
  checks.failures += runTestSuiteChild(take.c_str(), 0, {}, {});

  unlink(ready.c_str());
  unlink(release.c_str());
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

// Appends from several descriptions at once each land on bytes of their own: every record is
// whole and the length is all of them, and a reader racing them sees each only once it is stored.
// One writer gathers its records with writev, which must append them as one, so its records are
// found in runs of kGathered.
void appendsConcurrently(Checks &checks, const std::string &path) {
  constexpr int kWriters = 4;
  constexpr int kRecords = 64;
  constexpr size_t kRecord = 1500;
  constexpr int kGathered = 4;

  close(open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644));

  std::atomic<int> failed = 0;
  std::vector<std::thread> writers;
  for (int writer = 0; writer < kWriters; ++writer) {
    writers.emplace_back([&, writer] {
      auto descriptor = open(path.c_str(), O_WRONLY | O_APPEND);
      if (descriptor < 0) {
        failed.fetch_add(1);
        return;
      }

      char record[kRecord];
      memset(record, 'a' + writer, sizeof(record));
      record[kRecord - 1] = '\n';
      for (int at = 0; at < kRecords;) {
        if (!writer) {
          iovec vectors[kGathered];
          for (auto &vector : vectors) {
            vector = {record, sizeof(record)};
          }
          if (writev(descriptor, vectors, kGathered) != static_cast<ssize_t>(kGathered * kRecord)) {
            failed.fetch_add(1);
          }
          at += kGathered;
        } else {
          if (write(descriptor, record, sizeof(record)) != static_cast<ssize_t>(kRecord)) {
            failed.fetch_add(1);
          }
          ++at;
        }
      }
      close(descriptor);
    });
  }
  // Reads alongside them from a description of its own, which is never shown a byte before it is
  // stored, so finds none of the zeroes the appended range holds until then.
  std::atomic<bool> writing = true;
  std::atomic<bool> unstored = false;
  std::thread reader([&] {
    auto descriptor = open(path.c_str(), O_RDONLY);
    if (descriptor < 0) {
      failed.fetch_add(1);
      return;
    }
    char buffer[4096];
    for (;;) {
      auto last = !writing.load();
      auto got = read(descriptor, buffer, sizeof(buffer));
      if (got < 0) {
        failed.fetch_add(1);
        break;
      }
      if (memchr(buffer, 0, static_cast<size_t>(got))) {
        unstored = true;
      }
      if (!got && last) {
        break;
      }
    }
    close(descriptor);
  });

  for (auto &writer : writers) {
    writer.join();
  }
  writing = false;
  reader.join();
  checks.check(!failed.load(), "an appending write failed");
  checks.check(!unstored.load(), "a reader was shown an append before it was stored");

  auto descriptor = open(path.c_str(), O_RDONLY);
  constexpr size_t kTotal = kWriters * kRecords * kRecord;
  checks.check(lengthOf(descriptor) == static_cast<off_t>(kTotal),
               "concurrent appends left the wrong length");

  std::vector<char> contents(kTotal);
  checks.check(pread(descriptor, contents.data(), kTotal, 0) == static_cast<ssize_t>(kTotal),
               "reading the appended file failed");
  close(descriptor);

  int counts[kWriters] = {};
  bool whole = true;
  bool gathered = true;
  for (size_t at = 0; at < kTotal; at += kRecord) {
    auto letter = contents[at];
    auto writer = letter - 'a';
    if ((writer < 0) || (writer >= kWriters) || (contents[at + kRecord - 1] != '\n') ||
        (memchr(contents.data() + at, '\n', kRecord - 1) != nullptr)) {
      whole = false;
      break;
    }
    for (size_t inside = 1; inside + 1 < kRecord; ++inside) {
      if (contents[at + inside] != letter) {
        whole = false;
      }
    }

    // The gathering writer's records come in runs: the first of each run starts one.
    if (!writer && !(counts[0] % kGathered)) {
      for (int next = 1; next < kGathered; ++next) {
        if (contents[at + next * kRecord] != letter) {
          gathered = false;
        }
      }
    }
    ++counts[writer];
  }
  checks.check(whole, "two appends landed on the same bytes");
  checks.check(gathered, "an appending writev was split");
  for (int writer = 0; writer < kWriters; ++writer) {
    checks.check(!whole || (counts[writer] == kRecords), "a writer's appends went missing");
  }
}

// One description writes a file while another keeps shortening it, as a program logging to a file
// does while another reopens it with O_TRUNC. Every write succeeds, and the file ends with the last
// write since it was last shortened, whole: one shortened in the middle is written again after it.
void writesWhileShortened(Checks &checks, const std::string &path) {
  constexpr int kWrites = 500;
  constexpr size_t kRecord = 300;

  auto descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (!checks.check(descriptor >= 0, "opening a file to shorten while written failed")) {
    return;
  }

  std::atomic<bool> writing = true;
  std::atomic<int> shortened = 0;
  std::thread shortener([&] {
    while (writing.load()) {
      auto other = open(path.c_str(), O_WRONLY | O_TRUNC);
      if (other >= 0) {
        close(other);
        shortened.fetch_add(1);
      }
      usleep(2000);
    }
  });

  char record[kRecord];
  memset(record, 'w', sizeof(record));
  int failed = 0;
  for (int count = 0; count < kWrites; ++count) {
    if (write(descriptor, record, sizeof(record)) != static_cast<ssize_t>(kRecord)) {
      ++failed;
    }
  }
  writing = false;
  shortener.join();
  close(descriptor);

  checks.check(!failed, "a write failed while another description shortened the file");
  checks.check(shortened.load() > 0, "the file was never shortened while written");

  // Shortened writes leave holes, which read as zeroes; anything else is a write's.
  descriptor = open(path.c_str(), O_RDONLY);
  auto length = lengthOf(descriptor);
  std::vector<char> contents(static_cast<size_t>(std::max<off_t>(length, 0)));
  checks.check(pread(descriptor, contents.data(), contents.size(), 0) ==
                   static_cast<ssize_t>(contents.size()),
               "reading the shortened file failed");
  close(descriptor);

  auto stray = std::any_of(contents.begin(), contents.end(),
                           [](char byte) { return (byte != 0) && (byte != 'w'); });
  checks.check(!stray, "a file written while shortened holds bytes nobody wrote");
  if (contents.size() >= kRecord) {
    auto last = std::all_of(contents.end() - kRecord, contents.end(),
                            [](char byte) { return byte == 'w'; });
    checks.check(last, "the last write to a shortened file was not whole");
  }
}
} // namespace

int sharesFiles(const std::string &root, bool holes, bool countsHoles) {
  Checks checks{root};
  auto path = root + "/shared-files.txt";

  sharesLength(checks, path);
  sharesWithChild(checks, path);
  appendsConcurrently(checks, path);
  writesWhileShortened(checks, path);
  preallocates(checks, path);
  followsFile(checks, path);
  reportsGrowth(checks, path);
  reportsInPage(checks, path);
  punchesHoles(checks, path, holes);
  countsBlocks(checks, path, countsHoles);
  listsUnderReusedNumber(checks, root + "/shared-files");
  locksAlone(checks, path);
  locksDescriptions(checks, path);
  locksBetweenProcesses(checks, path);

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

  // Takes the parent's locks' counterparts, says so, and waits to be let go.
  constexpr const char kHold[] = "hold:";
  if (!strncmp(request, kHold, sizeof(kHold) - 1)) {
    std::string path = request + sizeof(kHold) - 1;
    auto descriptor = open(path.c_str(), O_RDWR);
    if ((descriptor < 0) || setLock(descriptor, F_SETLK, F_WRLCK, 0, 10) ||
        setLock(descriptor, F_SETLK, F_RDLCK, 20, 10)) {
      return 1;
    }
    touch(path + ".ready");
    return appears(path + ".release") ? 0 : 1;
  }

  // Exits with the errno of taking the whole file, or zero.
  constexpr const char kTake[] = "take:";
  if (!strncmp(request, kTake, sizeof(kTake) - 1)) {
    auto descriptor = open(request + sizeof(kTake) - 1, O_RDWR);
    if (descriptor < 0) {
      return 1;
    }
    return setLock(descriptor, F_SETLK, F_WRLCK, 0, 0) ? errno : 0;
  }
  return 2;
}
} // namespace desktop::shared_files_test
