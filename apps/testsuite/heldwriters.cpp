/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/system/system.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// A volume holding back programs that write faster than it does, and the long writes it hands out
// in parts to do so. See services/files.md#holding-writers-back.
namespace desktop::heldwriters_test {
namespace {

using namespace std::chrono_literals;

constexpr size_t kMegabyte = 1024 * 1024;
constexpr size_t kPageSize = 4096;

// Well over what a volume may hold with the memory the shortage below leaves, on a machine of 2 GB.
constexpr size_t kLength = 24 * kMegabyte + 100;

struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Holding writers back: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

unsigned char patternAt(size_t at) {
  return static_cast<unsigned char>((at * 13 + at / kPageSize) & 0xff);
}

std::vector<unsigned char> pattern(size_t length) {
  std::vector<unsigned char> bytes(length);
  for (size_t at = 0; at < length; ++at) {
    bytes[at] = patternAt(at);
  }
  return bytes;
}

// Whether a file holds exactly `wanted`.
bool holds(const std::string &path, const std::vector<unsigned char> &wanted) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  std::vector<unsigned char> found(wanted.size() + 1);
  size_t done = 0;
  while (descriptor >= 0) {
    auto moved = read(descriptor, found.data() + done, found.size() - done);
    if (moved <= 0) {
      break;
    }
    done += static_cast<size_t>(moved);
  }
  close(descriptor);
  return (done == wanted.size()) && !memcmp(found.data(), wanted.data(), done);
}

// A shortage while it lasts, leaving `leaving` bytes of what is available.
class Shortage {
public:
  explicit Shortage(uint64_t leaving) {
    SystemMemoryInfo info = {};
    uint64_t before = 0;
    auto okay = base::systemMemoryInfo(&info) == SystemCallError::kSuccess;
    auto left = std::min(info.availablePages, leaving / std::max<uint64_t>(1, info.pageSize));
    pretending_ = okay && (base::systemSimulateShortage(info.availablePages - left, &before) ==
                           SystemCallError::kSuccess);

    // Past how long a volume goes by what it last knew.
    std::this_thread::sleep_for(50ms);
  }
  ~Shortage() {
    uint64_t before = 0;
    if (pretending_) {
      (void)base::systemSimulateShortage(0, &before);
    }
  }
  Shortage(const Shortage &) = delete;
  Shortage &operator=(const Shortage &) = delete;

  bool pretending() const { return pretending_; }

  // A little more than the kernel's sweep keeps free, so that it does not go on taking the pages
  // of whatever runs, which an emulated processor would then hardly get past.
  static uint64_t mild() {
    SystemMemoryInfo info = {};
    (void)base::systemMemoryInfo(&info);
    return info.totalPages * info.pageSize / 16 + 32 * kMegabyte;
  }

private:
  bool pretending_ = false;
};

// Watches, from a thread of its own while it lasts, how many bytes become dirty, and whether a file
// is ever shown at a length between none and `whole`.
class Watch {
public:
  Watch(const std::string &path, size_t whole)
      : descriptor_(open(path.c_str(), O_RDONLY)), before_(dirty()), thread_([this, whole] {
          while (!done_) {
            most_ = std::max<uint64_t>(most_, dirty());
            struct stat seen = {};
            partial_ = partial_ || (!fstat(descriptor_, &seen) && seen.st_size &&
                                    (seen.st_size != static_cast<off_t>(whole)));
            std::this_thread::sleep_for(100us);
          }
        }) {}
  ~Watch() { stop(); }
  Watch(const Watch &) = delete;
  Watch &operator=(const Watch &) = delete;

  uint64_t stop() {
    if (thread_.joinable()) {
      done_ = true;
      thread_.join();
      close(descriptor_);
    }
    return (most_ > before_) ? most_ - before_ : 0;
  }
  bool partial() const { return partial_; }

private:
  static uint64_t dirty() {
    SystemMemoryInfo info = {};
    (void)base::systemMemoryInfo(&info);
    return info.dirtyPages * info.pageSize;
  }

  int descriptor_;
  uint64_t before_;
  std::atomic<uint64_t> most_ = 0;
  std::atomic_bool partial_ = false;
  std::atomic_bool done_ = false;
  std::thread thread_;
};

// One write() of the whole, and then stores through a mapping, each far more than may be held.
void bounded(Checks &checks, const std::string &path) {
  // The most that may be dirty beyond what was: a tenth of what is left, with what is dirty, what a
  // volume lets in at once, and some for what else is running.
  auto leaving = Shortage::mild();
  auto most = leaving / 8 + kMegabyte;

  auto wanted = pattern(kLength);
  uint64_t written = 0;
  uint64_t stored = 0;
  {
    auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (!checks.check(descriptor >= 0, "making a file failed")) {
      return;
    }
    Shortage shortage(leaving);
    checks.check(shortage.pretending(), "simulating a shortage failed");

    Watch writing(path, kLength);
    checks.check(write(descriptor, wanted.data(), kLength) == static_cast<ssize_t>(kLength),
                 "a long write failed");
    written = writing.stop();
    checks.check(!writing.partial(), "part of a write was shown before the rest was stored");
    close(descriptor);
  }
  checks.check(holds(path, wanted), "a long write did not store what it was given");

  {
    auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
    checks.check(!ftruncate(descriptor, static_cast<off_t>(kLength)), "growing a file failed");
    auto *mapped = static_cast<unsigned char *>(
        mmap(nullptr, kLength, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0));
    close(descriptor);
    if (!checks.check(mapped != MAP_FAILED, "mapping a file failed")) {
      return;
    }
    Shortage shortage(leaving);
    Watch storing(path, kLength);
    memcpy(mapped, wanted.data(), kLength);
    stored = storing.stop();
    munmap(mapped, kLength);
  }
  checks.check(holds(path, wanted), "stores through a mapping were lost");

  checks.check(written <= most, "a long write left too much unwritten");
  checks.check(stored <= most, "stores through a mapping left too much unwritten");
  desktop::base::logInfo(
      "Writing %zu bytes left at most %llu unwritten, and storing them %llu, of %llu allowed.",
      kLength, static_cast<unsigned long long>(written), static_cast<unsigned long long>(stored),
      static_cast<unsigned long long>(most));
}

// What is stored reads back at once, whatever has become of the page since: written back, on its
// way to the volume, or dropped from memory after either, as the sweep does with it here. For a
// moment only, since it drops everything else that is running too.
void readsBack(Checks &checks, const std::string &path) {
  constexpr size_t kSpan = 6 * kMegabyte;
  constexpr auto kMoment = 2s;
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(!ftruncate(descriptor, kSpan), "growing a file to read back failed");
  auto *mapped = static_cast<unsigned char *>(
      mmap(nullptr, kSpan, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0));
  close(descriptor);
  if (!checks.check(mapped != MAP_FAILED, "mapping a file to read back failed")) {
    return;
  }

  auto wanted = pattern(kSpan);
  std::atomic<size_t> stored = 0;
  std::atomic<size_t> lost = 0;
  std::atomic_bool done = false;
  {
    Shortage shortage(0);
    // Here and there rather than in order, so that it comes to a page on its way while it still is.
    std::thread reader([&] {
      size_t next = 1;
      while (!done) {
        next = next * 1103515245 + 12345;
        if (auto pages = stored / kPageSize) {
          auto page = (next >> 16) % pages * kPageSize;
          lost += (memcmp(mapped + page, wanted.data() + page, kPageSize) != 0) ? 1 : 0;
        }
      }
    });
    auto until = std::chrono::steady_clock::now() + kMoment;
    while ((stored < kSpan) && (std::chrono::steady_clock::now() < until)) {
      memcpy(mapped + stored, wanted.data() + stored, kPageSize);
      stored += kPageSize;
    }
    done = true;
    reader.join();
  }
  munmap(mapped, kSpan);
  checks.check(!lost, "a page read back without what was stored in it");
  std::fill(wanted.begin() + static_cast<ptrdiff_t>(stored.load()), wanted.end(), 0);
  checks.check(holds(path, wanted), "what was read back was not kept");
}

// Appends longer than a part, from several descriptions at once, do not mix: each is given the
// whole of its range before its first part is stored.
void appends(Checks &checks, const std::string &path) {
  constexpr size_t kWriters = 3;
  constexpr size_t kRounds = 2;
  constexpr size_t kEach = 2 * kMegabyte + 777;

  auto made = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  checks.check((made >= 0) && !close(made), "making a file to append to failed");
  std::atomic<int> failed = 0;
  std::vector<std::thread> writers;
  for (size_t writer = 0; writer < kWriters; ++writer) {
    writers.emplace_back([&, writer] {
      std::vector<unsigned char> bytes(kEach, static_cast<unsigned char>('a' + writer));
      auto descriptor = open(path.c_str(), O_WRONLY | O_APPEND);
      for (size_t round = 0; round < kRounds; ++round) {
        failed += write(descriptor, bytes.data(), kEach) != static_cast<ssize_t>(kEach);
      }
      failed += close(descriptor) != 0;
    });
  }
  for (auto &writer : writers) {
    writer.join();
  }
  checks.check(!failed, "a long append failed");

  std::vector<unsigned char> found(kWriters * kRounds * kEach + 1);
  auto descriptor = open(path.c_str(), O_RDONLY);
  checks.check(read(descriptor, found.data(), found.size()) ==
                   static_cast<ssize_t>(found.size() - 1),
               "long appends did not add up to the file");
  close(descriptor);
  auto mixed = false;
  size_t count[kWriters] = {};
  for (size_t at = 0; at + kEach < found.size(); at += kEach) {
    mixed = mixed || (found[at] < 'a') || (found[at] >= 'a' + kWriters) ||
            !std::all_of(found.begin() + static_cast<ptrdiff_t>(at),
                         found.begin() + static_cast<ptrdiff_t>(at + kEach),
                         [&](unsigned char byte) { return byte == found[at]; });
    if (!mixed) {
      ++count[found[at] - 'a'];
    }
  }
  checks.check(!mixed, "long appends were mixed");
  checks.check(std::all_of(std::begin(count), std::end(count),
                           [](size_t rounds) { return rounds == kRounds; }),
               "a long append was lost");
}

// A long write over what a file holds, from inside one page to inside another, changes only its
// range, and space set aside with posix_fallocate reads as zeroes and takes stores.
void overwrites(Checks &checks, const std::string &path) {
  constexpr size_t kFrom = kMegabyte / 2 + 300;
  constexpr size_t kPart = 3 * kMegabyte + 50;
  auto wanted = pattern(5 * kMegabyte);
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(write(descriptor, wanted.data(), wanted.size()) ==
                       static_cast<ssize_t>(wanted.size()) &&
                   !fsync(descriptor),
               "writing a file to overwrite failed");
  std::vector<unsigned char> over(kPart, 0xee);
  std::copy(over.begin(), over.end(), wanted.begin() + kFrom);
  checks.check(pwrite(descriptor, over.data(), kPart, kFrom) == static_cast<ssize_t>(kPart),
               "a long overwrite failed");

  // Past the end, leaving a hole.
  auto past = wanted.size() + 3 * kPageSize + 5;
  wanted.resize(past);
  wanted.insert(wanted.end(), over.begin(), over.end());
  checks.check(pwrite(descriptor, over.data(), kPart, static_cast<off_t>(past)) ==
                   static_cast<ssize_t>(kPart),
               "a long write past the end failed");
  close(descriptor);
  checks.check(holds(path, wanted), "a long overwrite changed something else");

  descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  checks.check(!posix_fallocate(descriptor, 0, 2 * kMegabyte), "setting space aside failed");
  wanted.assign(2 * kMegabyte, 0);
  checks.check(holds(path, wanted), "space set aside does not read as zeroes");
  auto *mapped = static_cast<unsigned char *>(
      mmap(nullptr, wanted.size(), PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0));
  if (checks.check(mapped != MAP_FAILED, "mapping space set aside failed")) {
    mapped[kMegabyte + 9] = wanted[kMegabyte + 9] = 7;
    munmap(mapped, wanted.size());
  }
  checks.check(!fsync(descriptor), "writing space set aside failed");
  close(descriptor);
  checks.check(holds(path, wanted), "a store into space set aside was lost");
}
} // namespace

int holdsWritersBack(const std::string &path) {
  Checks checks;
  bounded(checks, path);
  readsBack(checks, path);
  appends(checks, path);
  overwrites(checks, path);
  checks.check(!unlink(path.c_str()), "removing the file failed");
  return checks.failures;
}
} // namespace desktop::heldwriters_test
