/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Copies out of mappings whose pages can fail
 *   Desktop Test Suite
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/mapped.h>
#include <base/pager.h>
#include <base/pageset.h>
#include <base/port.h>
#include <base/system/exception.h>
#include <base/system/pager.h>
#include <base/vmar.h>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

// copyMapped (base/mapped.h), which read() copies a file's pages with: that it copies what memcpy
// does, and that a page its pager fails ends the copy with the bytes before it copied and the
// reason, not the program. See kernel/exceptions.md#recovering-from-a-failed-page.
namespace desktop {
namespace {

constexpr size_t kPageSize = 4096;

// Two of the runs a fault asks its pager for, so that a copy crosses from one to the other.
constexpr size_t kPages = 32;

unsigned char patterned(size_t index) {
  return static_cast<unsigned char>((index * 7 + index / kPageSize + 3) % 251);
}

// A pageset of kPages patterned pages, mapped for reading and writing, whose pager supplies each
// page asked for but the one it is told to fail.
class FailingFile {
public:
  static constexpr size_t kNone = SIZE_MAX;

  FailingFile()
      : port_(base::Port::create()), pager_(base::Pager::create(port_)),
        pages_(pager_.createPageset(kKey, kPages * kPageSize)),
        source_(base::Pageset::create(kPageSize)),
        view_(base::VmarRef::reserve(kCurrentAddressSpace, kPages * kPageSize)),
        sourceView_(base::VmarRef::reserve(kCurrentAddressSpace, kPageSize)) {
    source_.alloc(0, kPageSize);
    at_ = reinterpret_cast<unsigned char *>(
        view_.map(pages_, kPages * kPageSize, MemoryPermissions::kReadWrite));
    filling_ = reinterpret_cast<unsigned char *>(
        sourceView_.map(source_, kPageSize, MemoryPermissions::kReadWrite));
    server_ = std::thread([this] { serve(); });
  }

  ~FailingFile() {
    PortPacket stop{};
    stop.type = PortPacket::Type::kUser;
    (void)base::portSend(port_.handle(), &stop);
    server_.join();
  }

  unsigned char *at() const { return at_; }
  int failures() const { return failures_; }

  // Has every page asked for again, and `page` failed from now on.
  void fail(size_t page) {
    failing_ = page;
    pager_.discard(pages_, 0, kPages * kPageSize);
  }

private:
  static constexpr uintptr_t kKey = 0x6d617070;

  void serve() {
    for (;;) {
      PortPacket packet{};
      size_t count = 1;
      if ((base::portWait(port_.handle(), &packet, &count, kDeadlineNever) !=
           SystemCallError::kSuccess) ||
          (packet.type != PortPacket::Type::kPager)) {
        return;
      }

      // Reads only: nothing here writes a page that was supplied.
      if (packet.pager.command != PagerCommand::kRead) {
        ++failures_;
        (void)base::pagerRefuseWrites(pager_.handle(), pages_.handle(), packet.pager.offset,
                                      packet.pager.length, SystemCallError::kAccessDenied);
        continue;
      }
      if ((packet.pager.fault < packet.pager.offset) ||
          (packet.pager.fault >= packet.pager.offset + packet.pager.length)) {
        ++failures_;
      }
      for (size_t offset = packet.pager.offset; offset < packet.pager.offset + packet.pager.length;
           offset += kPageSize) {
        if (offset / kPageSize == failing_) {
          pager_.fail(pages_, offset, kPageSize, SystemCallError::kUnexpected);
          continue;
        }
        for (size_t index = 0; index < kPageSize; ++index) {
          filling_[index] = patterned(offset + index);
        }
        pager_.supply(pages_, offset, source_, 0, kPageSize);
      }
    }
  }

  base::Port port_;
  base::Pager pager_;
  base::Pageset pages_;
  base::Pageset source_;
  base::Vmar view_;
  base::Vmar sourceView_;
  unsigned char *at_ = nullptr;
  unsigned char *filling_ = nullptr;
  std::atomic<size_t> failing_ = kNone;
  std::atomic<int> failures_ = 0;
  std::thread server_;
};

// Copies `size` bytes from `offset` in a file whose page `failing` fails, and checks how far the
// copy got, why it ended and that nothing outside what it was given was written.
int checkCopy(const FailingFile &file, size_t failing, size_t offset, size_t size) {
  constexpr size_t kGuard = 64;
  constexpr unsigned char kUntouched = 0xee;
  std::vector<unsigned char> into(size + 2 * kGuard, kUntouched);

  auto stop =
      std::min(offset + size,
               failing == FailingFile::kNone ? SIZE_MAX : std::max(offset, failing * kPageSize));
  auto whole = stop == offset + size;
  auto wanted = whole ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
  size_t copied = SIZE_MAX;
  auto status = base::copyMapped(into.data() + kGuard, file.at() + offset, size, &copied);

  auto right = (status == wanted) && (copied == stop - offset);
  for (size_t index = 0; right && (index < copied); ++index) {
    right = into[kGuard + index] == patterned(offset + index);
  }
  for (size_t index = 0; right && (index < kGuard); ++index) {
    right = (into[index] == kUntouched) && (into[kGuard + size + index] == kUntouched);
  }
  if (!right) {
    base::logError("Copying %zu bytes from %zu of a file whose page %zd fails: %ld with %zu "
                   "copied, not %ld with %zu.",
                   size, offset, static_cast<ssize_t>(failing), static_cast<long>(status), copied,
                   static_cast<long>(wanted), stop - offset);
  }
  return right ? 0 : 1;
}

// Every length its branches change over at, from and to every alignment a vector has, then large
// ones, the last past the cache on x86-64.
int checkSizes() {
  constexpr size_t kLongest = 300;
  constexpr size_t kAlignments = 64;
  constexpr size_t kLarge[] = {4096, 65536 + 13, (1024 * 1024) + 5, (32 * 1024 * 1024) + 9};

  auto check = [](size_t length, size_t from, size_t to, const std::vector<unsigned char> &source,
                  std::vector<unsigned char> &into, size_t extent) {
    std::fill_n(into.begin(), extent, 0xee);
    size_t copied = SIZE_MAX;
    auto status = base::copyMapped(into.data() + to, source.data() + from, length, &copied);
    auto right = (status == SystemCallError::kSuccess) && (copied == length) &&
                 !memcmp(into.data() + to, source.data() + from, length) &&
                 std::all_of(into.begin(), into.begin() + to,
                             [](unsigned char byte) { return byte == 0xee; }) &&
                 std::all_of(into.begin() + to + length, into.begin() + extent,
                             [](unsigned char byte) { return byte == 0xee; });
    if (!right) {
      base::logError("A mapped copy of %zu bytes from offset %zu to %zu is wrong.", length, from,
                     to);
    }
    return right;
  };

  std::vector<unsigned char> source(kLarge[std::size(kLarge) - 1] + 2 * kAlignments);
  std::vector<unsigned char> into(source.size());
  for (size_t index = 0; index < source.size(); ++index) {
    source[index] = patterned(index);
  }
  for (size_t length = 0; length <= kLongest; ++length) {
    for (size_t from = 0; from < kAlignments; from += 3) {
      for (size_t to = 0; to < kAlignments; to += 5) {
        if (!check(length, from, to, source, into, kLongest + 2 * kAlignments)) {
          return 1;
        }
      }
    }
  }
  for (auto length : kLarge) {
    if (!check(length, 5, 11, source, into, length + 2 * kAlignments)) {
      return 1;
    }
  }
  return 0;
}

// A page that fails first, in the middle of a run, last of one and last of all, met by copies of
// the whole file and by small ones that reach over the page's start; and then, once it no longer
// fails, not at all, since a failure is not remembered.
int checkFailingPages(FailingFile &file) {
  int failures = 0;
  constexpr size_t kLength = kPages * kPageSize;
  for (size_t failing : {size_t(0), size_t(5), size_t(15), size_t(16), kPages - 1}) {
    for (size_t offset : {size_t(0), size_t(100)}) {
      file.fail(failing);
      failures += checkCopy(file, failing, offset, kLength - offset);
      failures += checkCopy(file, failing, offset, kLength - offset);
    }
    for (size_t size = 1; size <= 200; ++size) {
      auto before = std::min(size / 2, failing * kPageSize);
      failures += checkCopy(file, failing, failing * kPageSize - before, size);
    }
    file.fail(FailingFile::kNone);
    failures += checkCopy(file, FailingFile::kNone, 0, kLength);
  }
  return failures;
}

// Two threads after pages of the same run, one of which fails: only the thread that needs it is
// told so. Each round has the run asked for again.
int checkWaitersApart(FailingFile &file) {
  constexpr int kRounds = 100;
  constexpr size_t kFailing = 5;
  int failures = 0;
  for (int round = 0; round < kRounds; ++round) {
    file.fail(kFailing);
    std::atomic<int> ready = 0;
    int results[2] = {};
    std::thread readers[2];
    for (size_t index = 0; index < 2; ++index) {
      readers[index] = std::thread([&, index] {
        ++ready;
        while (ready < 2) {
        }
        results[index] = checkCopy(file, kFailing, (index ? kFailing : 2) * kPageSize, 1000);
      });
    }
    for (auto &reader : readers) {
      reader.join();
    }
    failures += results[0] + results[1];
  }
  return failures;
}

// Into a mapped file whose page fails, which is the caller's buffer that is at fault.
int checkFailingTarget(FailingFile &file) {
  file.fail(3);
  std::vector<unsigned char> source(2 * kPageSize, 0x5a);
  size_t copied = SIZE_MAX;
  auto status =
      base::copyMapped(file.at() + 3 * kPageSize + 8, source.data(), kPageSize / 2, &copied);
  if ((status != SystemCallError::kFault) || copied) {
    base::logError("Copying into a page that fails: %ld with %zu copied.",
                   static_cast<long>(status), copied);
    return 1;
  }
  return 0;
}

// The base library named its copy before the program ran, so no other routine can be, nor one
// that is not a range of user memory with a recovery outside it.
int checkOneRecovery() {
  static const char kCode[16] = {};
  auto *kernel = reinterpret_cast<const char *>(0xffff800000000000);
  struct {
    const char *start;
    const char *end;
    const char *recovery;
    SystemCallError wanted;
  } const cases[] = {
      {kCode, kCode + 8, kCode + 8, SystemCallError::kAlready},
      {kCode, kCode, kCode + 8, SystemCallError::kInvalid},
      {kCode + 8, kCode, kCode + 8, SystemCallError::kInvalid},
      {kCode, kCode + 8, kCode + 4, SystemCallError::kInvalid},
      {kernel, kernel + 8, kCode, SystemCallError::kInvalid},
      {kCode, kCode + 8, kernel, SystemCallError::kInvalid},
  };
  int failures = 0;
  for (const auto &tried : cases) {
    auto status = base::exceptionSetRecovery(tried.start, tried.end, tried.recovery);
    if (status != tried.wanted) {
      base::logError("Naming a recovery, case %zd: %ld, not %ld.", &tried - cases,
                     static_cast<long>(status), static_cast<long>(tried.wanted));
      ++failures;
    }
  }
  return failures;
}
} // namespace

int testMappedCopies() {
  int failures = checkSizes();
  failures += checkOneRecovery();

  FailingFile file;
  failures += checkFailingPages(file);
  failures += checkWaitersApart(file);
  failures += checkFailingTarget(file);
  if (file.failures()) {
    base::logError("The pager was asked for %d thing(s) it did not expect.", file.failures());
  }
  return failures + file.failures();
}
} // namespace desktop
