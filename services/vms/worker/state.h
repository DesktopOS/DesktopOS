/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A saved guest
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <type_traits>
#include <vector>

// A guest saved to a file, which a worker resumes in place of booting Linux
// (services/vms.md#saved-guests). The file is a Header, the record of everything but the
// memory, and then the memory, page aligned: a table of runs of pages and the pages of each in
// turn. Nothing in it is meant to be read by another build of the worker, which refuses a file of
// another version.
namespace desktop::vms::worker {

// What a guest's record is written into.
class Saved {
public:
  template <typename T> Saved &put(const T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    return bytes(&value, sizeof(value));
  }
  Saved &bytes(const void *data, size_t size) {
    record_.append(static_cast<const char *>(data), size);
    return *this;
  }
  Saved &text(const std::string &value) {
    put(static_cast<uint32_t>(value.size()));
    return bytes(value.data(), value.size());
  }

  const std::string &record() const { return record_; }

private:
  std::string record_;
};

// A record being read. Once a read fails, every later one does, and leaves what it reads into as it
// was.
class Loaded {
public:
  explicit Loaded(std::string record) : record_(std::move(record)) {}

  template <typename T> bool get(T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    return bytes(&value, sizeof(value));
  }
  bool bytes(void *data, size_t size) {
    if (failed_ || (size > record_.size() - at_)) {
      failed_ = true;
      return false;
    }
    memcpy(data, record_.data() + at_, size);
    at_ += size;
    return true;
  }
  bool text(std::string &value) {
    uint32_t size = 0;
    if (!get(size) || (size > record_.size() - at_)) {
      failed_ = true;
      return false;
    }
    value.assign(record_.data() + at_, size);
    at_ += size;
    return true;
  }

  bool failed() const { return failed_; }
  bool finished() const { return !failed_ && (at_ == record_.size()); }

private:
  std::string record_;
  size_t at_ = 0;
  bool failed_ = false;
};

// The start of the file.
struct StateHeader {
  static constexpr char kMagic[8] = {'D', 'E', 'S', 'K', 'G', 'U', 'E', 'S'};
  // Changed whenever what a worker writes changes.
  static constexpr uint32_t kVersion = 6;
  // The architecture's ELF machine number.
#if defined(__x86_64__)
  static constexpr uint32_t kArchitecture = 62;
#elif defined(__aarch64__)
  static constexpr uint32_t kArchitecture = 183;
#endif

  char magic[8];
  uint32_t version;
  uint32_t architecture;

  // What the guest was started with: the worker's and the Linux component's files, as
  // VmHost.start names them, and the memory and processors it was given.
  uint64_t component;
  uint64_t bytes;
  uint64_t most;
  uint32_t processors;
  uint32_t unused;

  // The computer it was saved on, as Machine::hostFeatures says it.
  uint64_t features;

  // The GPU Linux was given (HostGpu::identity), zero for none.
  uint64_t gpu;

  // Linux's disk as it was saved: its file's inode, length and time of its last change, all zero
  // for none.
  uint64_t diskInode;
  uint64_t diskSize;
  uint64_t diskModified;

  // The record's length, which follows, and where the table of runs is and how many it holds.
  uint64_t recordSize;
  uint64_t runsAt;
  uint64_t runs;
};

// A run of pages saved, as an offset and a length in the memory's pageset, both in pages.
struct StateRun {
  uint64_t first;
  uint64_t pages;
};

// A saved file, opened and checked so far as it can be before the guest is made: its header and
// its record, and the file, at the table of runs.
struct SavedGuest {
  StateHeader header = {};
  std::string record;
  int file = -1;
};
} // namespace desktop::vms::worker
