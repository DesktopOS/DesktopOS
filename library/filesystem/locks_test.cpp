/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// Byte-range locks on the build machine: user-include/filesystem/locks.h, the table every file
// system's FileLocks channels share. The waiting and the channels around it are checked by the
// suite's sharesFiles, against each file system.
#include <cstdio>
#include <filesystem/locks.h>

namespace {
using desktop::filesystem::RangeLocks;
using Kind = RangeLocks::Kind;

int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

// Owners are compared by address, so any two distinct objects will do.
char ownerA;
char ownerB;
const void *const a = &ownerA;
const void *const b = &ownerB;

// Whether `owner` holds exactly [start, end) as one lock of the given kind.
bool holds(const RangeLocks &locks, const void *owner, uint64_t start, uint64_t end,
           bool exclusive) {
  for (const auto &lock : locks.locks()) {
    if ((lock.owner == owner) && (lock.start == start) && (lock.end == end) &&
        (lock.exclusive == exclusive)) {
      return true;
    }
  }
  return false;
}

size_t countOf(const RangeLocks &locks, const void *owner) {
  size_t count = 0;
  for (const auto &lock : locks.locks()) {
    count += (lock.owner == owner) ? 1 : 0;
  }
  return count;
}

void conflicts() {
  RangeLocks locks;
  locks.set(a, 1, 10, 20, Kind::kShared);
  check("shared locks share", !locks.conflict(b, 15, 25, Kind::kShared));
  check("an exclusive lock conflicts with a shared one",
        locks.conflict(b, 15, 25, Kind::kExclusive));
  check("ranges that only touch do not conflict", !locks.conflict(b, 20, 30, Kind::kExclusive));
  check("nor do ones before", !locks.conflict(b, 0, 10, Kind::kExclusive));
  check("an owner never conflicts with itself", !locks.conflict(a, 0, 100, Kind::kExclusive));
  check("unlocking conflicts with nothing", !locks.conflict(b, 0, 100, Kind::kNone));

  locks.set(b, 2, 30, RangeLocks::kForever, Kind::kExclusive);
  auto *found = locks.conflict(a, 25, 40, Kind::kShared);
  check("an exclusive lock to the end conflicts with a shared one",
        found && (found->owner == b) && (found->process == 2) && (found->start == 30));

  locks.set(b, 2, 0, 5, Kind::kShared);
  found = locks.conflict(a, 0, RangeLocks::kForever, Kind::kExclusive);
  check("the first conflicting lock is reported", found && (found->start == 0));
}

void replaces() {
  RangeLocks locks;
  locks.set(a, 1, 0, 100, Kind::kExclusive);
  locks.set(a, 1, 40, 60, Kind::kNone);
  check("unlocking the middle splits a lock",
        holds(locks, a, 0, 40, true) && holds(locks, a, 60, 100, true) && (countOf(locks, a) == 2));

  locks.set(a, 1, 40, 60, Kind::kExclusive);
  check("filling the gap joins the pieces",
        holds(locks, a, 0, 100, true) && (countOf(locks, a) == 1));

  locks.set(a, 1, 20, 30, Kind::kShared);
  check("a downgrade in the middle leaves three locks",
        holds(locks, a, 0, 20, true) && holds(locks, a, 20, 30, false) &&
            holds(locks, a, 30, 100, true) && (countOf(locks, a) == 3));

  locks.set(a, 1, 0, 100, Kind::kShared);
  check("a downgrade of everything is one lock",
        holds(locks, a, 0, 100, false) && (countOf(locks, a) == 1));

  locks.set(a, 1, 100, 110, Kind::kShared);
  locks.set(a, 1, 120, 130, Kind::kShared);
  check("a touching lock of the same kind is joined",
        holds(locks, a, 0, 110, false) && holds(locks, a, 120, 130, false));
  locks.set(a, 1, 105, 125, Kind::kExclusive);
  check("an upgrade across two locks trims both",
        holds(locks, a, 0, 105, false) && holds(locks, a, 105, 125, true) &&
            holds(locks, a, 125, 130, false) && (countOf(locks, a) == 3));

  locks.set(b, 2, 200, 300, Kind::kShared);
  locks.set(a, 1, 0, RangeLocks::kForever, Kind::kNone);
  check("unlocking to the end drops everything", countOf(locks, a) == 0);
  check("and leaves other owners alone", holds(locks, b, 200, 300, false));

  locks.release(b);
  check("releasing an owner drops its locks", locks.locks().empty());
}

void limits() {
  // One wide lock and single bytes with gaps between them, up to the limit.
  constexpr uint64_t kWide = 1000000;
  RangeLocks locks;
  locks.set(a, 1, kWide, kWide + 10, Kind::kShared);
  for (uint64_t index = 1; index < RangeLocks::kOwnerLimit; ++index) {
    locks.set(a, 1, index * 2, index * 2 + 1, Kind::kShared);
  }
  check("an owner holds its limit", countOf(locks, a) == RangeLocks::kOwnerLimit);
  check("and is refused one more", !locks.set(a, 1, kWide * 2, kWide * 2 + 1, Kind::kShared));
  check("and a split that would leave one more",
        !locks.set(a, 1, kWide + 4, kWide + 5, Kind::kNone));
  check("without changing anything", (countOf(locks, a) == RangeLocks::kOwnerLimit) &&
                                         holds(locks, a, kWide, kWide + 10, false));

  check("a lock joining two is allowed", locks.set(a, 1, 3, 4, Kind::kShared));
  check("and leaves one fewer",
        holds(locks, a, 2, 5, false) && (countOf(locks, a) == RangeLocks::kOwnerLimit - 1));
}
} // namespace

int main() {
  conflicts();
  replaces();
  limits();
  return failures ? 1 : 0;
}
