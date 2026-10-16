/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Byte-range locks on one file
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace desktop::filesystem {

// One file's byte-range locks, as POSIX record locks (fcntl F_SETLK) have them. Each owner holds
// shared or exclusive locks on ranges of bytes, which need not be inside the file: an owner's
// shared locks conflict with no one's shared locks and with others' exclusive ones, and an owner
// never conflicts with itself. Setting a range replaces what the owner held there, splitting and
// joining its locks, so an owner's locks never overlap and two of the same kind never touch.
//
// Only the table: whether to wait, and who is waiting, is up to the service holding it. See
// FileLocks in services/filesystem.capnp and services/files.md#byte-range-locks. Header-only so it
// is tested on the build machine.
class RangeLocks {
public:
  // An end past every offset, which a lock of length zero reaches.
  static constexpr uint64_t kForever = UINT64_MAX;

  // How many ranges one owner may hold on one file. Each costs the service memory on the owner's
  // behalf.
  static constexpr size_t kOwnerLimit = 1024;

  enum class Kind { kNone, kShared, kExclusive };

  // A held lock on [start, end). `process` is what its owner said it was, reported to others.
  struct Lock {
    const void *owner = nullptr;
    uint64_t process = 0;
    uint64_t start = 0;
    uint64_t end = 0;
    bool exclusive = false;
  };

  // The lock another owner holds that `owner` taking [start, end) as `kind` would conflict with,
  // the one starting first if there are several, or null if there is none. Unlocking conflicts with
  // nothing.
  const Lock *conflict(const void *owner, uint64_t start, uint64_t end, Kind kind) const {
    const Lock *first = nullptr;
    if (kind == Kind::kNone) {
      return first;
    }

    for (const auto &lock : locks_) {
      if ((lock.owner != owner) && overlap(lock, start, end) &&
          ((kind == Kind::kExclusive) || lock.exclusive) &&
          (!first || (lock.start < first->start))) {
        first = &lock;
      }
    }
    return first;
  }

  // Makes `owner` hold [start, end) as `kind`, or nothing there for kNone, whatever it held there
  // before. Does not look at other owners: the caller asks conflict() first. False, changing
  // nothing, if the owner would hold more than kOwnerLimit ranges.
  bool set(const void *owner, uint64_t process, uint64_t start, uint64_t end, Kind kind) {
    std::vector<Lock> result;
    result.reserve(locks_.size() + 2);

    Lock taken{owner, process, start, end, kind == Kind::kExclusive};
    size_t held = (kind == Kind::kNone) ? 0 : 1;

    for (const auto &lock : locks_) {
      if (lock.owner != owner) {
        result.push_back(lock);
        continue;
      }

      // The same kind, overlapping or touching: one lock covers both.
      if ((kind != Kind::kNone) && (lock.exclusive == taken.exclusive) &&
          (lock.start <= taken.end) && (taken.start <= lock.end)) {
        taken.start = std::min(taken.start, lock.start);
        taken.end = std::max(taken.end, lock.end);
        continue;
      }

      if (!overlap(lock, start, end)) {
        result.push_back(lock);
        ++held;
        continue;
      }

      // What is left of it on either side of the range.
      if (lock.start < start) {
        auto before = lock;
        before.end = start;
        result.push_back(before);
        ++held;
      }
      if (end < lock.end) {
        auto after = lock;
        after.start = end;
        result.push_back(after);
        ++held;
      }
    }

    if (held > kOwnerLimit) {
      return false;
    }

    if (kind != Kind::kNone) {
      result.push_back(taken);
    }
    locks_ = std::move(result);
    return true;
  }

  // Drops everything `owner` holds, as when its channel closed.
  void release(const void *owner) {
    std::erase_if(locks_, [owner](const Lock &lock) { return lock.owner == owner; });
  }

  // Every lock held, in no particular order.
  const std::vector<Lock> &locks() const { return locks_; }

private:
  static bool overlap(const Lock &lock, uint64_t start, uint64_t end) {
    return (lock.start < end) && (start < lock.end);
  }

  std::vector<Lock> locks_;
};
} // namespace desktop::filesystem
