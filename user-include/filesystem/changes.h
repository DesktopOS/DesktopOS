/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Directory.watch reports
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/channel.h>
#include <deque>
#include <filesystem.capnp.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>

namespace desktop::filesystem {

// The change history of one directory's names, and the watches waiting on the next change. Shared
// by the volumes library/filesystem serves and the namespace's synthetic directories, so both
// number, merge and discard changes the same way. See Directory.watch in services/filesystem.capnp.
//
// Belongs to one executor, like the services holding it.
class Changes {
public:
  // The change count, reported by Directory.info and passed back by watchers.
  uint64_t count() const { return count_; }

  // Records a change to a name and wakes every waiter.
  void record(const std::string &name, ::ChangeKind kind) {
    ++count_;

    // A file written in several flushes appears as one change to a watcher that has not looked yet.
    // Renumbering the last entry keeps it after every watcher's `seen`.
    if (!recent_.empty() && (recent_.back().name == name) && (recent_.back().kind == kind)) {
      recent_.back().number = count_;
    } else {
      recent_.push_back({count_, name, kind});
      if (recent_.size() > kRemembered) {
        forgotten_ = recent_.front().number;
        recent_.pop_front();
      }
    }

    wake();
  }

  // Wakes every waiter without recording a change, for a directory that was removed.
  void wake() { waiters_.clear(); }

  // Returns a channel whose far end closes at the next change, at wake(), or when `owner` is
  // released. The caller awaits it and then rereads count().
  base::Channel park(const void *owner) {
    auto pair = base::Channel::create();
    waiters_.push_back({owner, std::move(pair.first)});
    return std::move(pair.second);
  }

  // Wakes whatever `owner` parked, as when a caller's channel closed.
  void release(const void *owner) {
    std::erase_if(waiters_, [owner](const auto &waiter) { return waiter.owner == owner; });
  }

  // Fills Directory.watch's results with what came after `seen`.
  template <typename Results> void answer(Results results, uint64_t seen) const {
    unsigned listed = 0;
    for (const auto &change : recent_) {
      listed += (change.number > seen) ? 1 : 0;
    }

    auto changes = results.initChanges(listed);
    unsigned index = 0;
    for (const auto &change : recent_) {
      if (change.number > seen) {
        changes[index].setName(change.name.c_str());
        changes[index].setKind(change.kind);
        ++index;
      }
    }

    // A `seen` ahead of this count was never issued by this object (it predates the directory or
    // service being recreated), so it says nothing about what was missed.
    results.setCount(count_);
    results.setComplete((seen >= forgotten_) && (seen <= count_));
  }

private:
  // How many changes are kept. A watcher further behind is told it missed changes and rescans, so
  // this bounds memory without affecting correctness.
  static constexpr size_t kRemembered = 32;

  struct Change {
    uint64_t number = 0;
    std::string name;
    ::ChangeKind kind = ::ChangeKind::CHANGED;
  };

  struct Waiter {
    const void *owner = nullptr;
    base::Channel wake;
  };

  std::deque<Change> recent_;
  uint64_t count_ = 0;

  // The newest change number dropped from recent_. A watcher that has seen fewer has missed
  // changes.
  uint64_t forgotten_ = 0;

  std::vector<Waiter> waiters_;
};
} // namespace desktop::filesystem
