/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The changes one directory's names have had, and the watches waiting for the next one. Shared by
// the volumes library/filesystem serves and the directories the namespace makes up, so that both
// number, merge and forget changes the same way. See Directory.watch in services/filesystem.capnp.
//
// Belongs to one executor, like the services that hold it.
class Changes {
public:
  // How many there have been, which is what Directory.info reports and a watcher next passes.
  uint64_t count() const { return count_; }

  // Records a change to a name and wakes every waiter.
  void record(const std::string &name, ::ChangeKind kind) {
    ++count_;

    // A file written in several flushes is one change to a watcher that has not yet looked.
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

  // Wakes every waiter without recording anything, for a directory that has gone.
  void wake() { waiters_.clear(); }

  // A channel whose far end closes at the next change, at wake(), or when `owner` is released. The
  // caller awaits the returned end and then looks at count() again.
  base::Channel park(const void *owner) {
    auto pair = base::Channel::create();
    waiters_.push_back({owner, std::move(pair.first)});
    return std::move(pair.second);
  }

  // Wakes what `owner` parked, which is what a caller whose channel closed leaves behind.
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

    // A count ahead of this one is one this never gave out -- from before the directory or its
    // service was made again -- and says nothing about what was missed.
    results.setCount(count_);
    results.setComplete((seen >= forgotten_) && (seen <= count_));
  }

private:
  // How many are remembered. A watcher further behind is told it missed some and looks at
  // everything, so this bounds memory rather than correctness.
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

  // The newest number dropped from recent_. A watcher that has seen fewer has missed something.
  uint64_t forgotten_ = 0;

  std::vector<Waiter> waiters_;
};
} // namespace desktop::filesystem
