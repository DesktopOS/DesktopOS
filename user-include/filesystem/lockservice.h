/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FileLocks channels
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/locks.h>
#include <memory>
#include <stdint.h>
#include <utility>
#include <vector>

namespace desktop::filesystem {

// One file's locks and the FileLocks calls waiting to take them. A file makes it the first time
// File.openLocks is asked, and each channel holding locks keeps a reference, so it lasts as long as
// either. Shared by the volumes library/filesystem serves, TmpFs and ArchiveFs, so every file
// system locks the same way. See services/files.md#byte-range-locks.
//
// Belongs to one executor, like the services holding it.
class LockState {
public:
  RangeLocks ranges;

  // Returns a channel whose far end closes at the next change to the locks, or when `owner` is
  // released. The caller awaits it and then looks again.
  base::Channel park(const void *owner) {
    auto pair = base::Channel::create();
    waiters_.push_back({owner, std::move(pair.first)});
    return std::move(pair.second);
  }

  // Wakes every waiter, after a change that may let one in.
  void wake() { waiters_.clear(); }

  // Drops everything `owner` holds and wakes every waiter, its own included, as when its channel
  // closed.
  void release(const void *owner) {
    ranges.release(owner);
    wake();
  }

private:
  struct Waiter {
    const void *owner = nullptr;
    base::Channel wake;
  };

  std::vector<Waiter> waiters_;
};

// Serves one FileLocks channel: the locks set through it are its own, and closing it releases them.
// The C library opens one per file in each process, so the owner of a lock is a process, as POSIX
// has it.
class LockService : public rpc::FileLocks::Service {
public:
  LockService(base::Executor &executor, std::shared_ptr<LockState> state, uint64_t process)
      : executor_(executor), state_(std::move(state)), process_(process) {}

  base::rpc::Handled set(SetContext context) override {
    uint64_t start = 0;
    uint64_t end = 0;
    if (!rangeOf(context.params().getStart(), context.params().getLength(), start, end)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto kind = kindOf(context.params().getKind());
    while (state_->ranges.conflict(this, start, end, kind)) {
      if (!context.params().getWait()) {
        context.results().setGranted(false);
        context.reply();
        co_return;
      }

      auto parked = state_->park(this);
      (void)co_await base::Awaitable(executor_, parked.handle());

      // Nobody to answer, and the locks this would have taken were released with the channel.
      if (ended_) {
        co_return;
      }
    }

    if (!state_->ranges.set(this, process_, start, end, kind)) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    // An unlock or a downgrade can let a waiter in. Waking on every change is simpler than telling
    // which ones can, and each waiter only looks again.
    state_->wake();
    context.results().setGranted(true);
    context.reply();
    co_return;
  }

  base::rpc::Handled test(TestContext context) override {
    uint64_t start = 0;
    uint64_t end = 0;
    if (!rangeOf(context.params().getStart(), context.params().getLength(), start, end)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    const auto *found =
        state_->ranges.conflict(this, start, end, kindOf(context.params().getKind()));
    auto results = context.results();
    results.setConflict(found != nullptr);
    if (found) {
      results.setStart(found->start);
      results.setLength((found->end == RangeLocks::kForever) ? 0 : found->end - found->start);
      results.setKind(found->exclusive ? ::LockKind::EXCLUSIVE : ::LockKind::SHARED);
      results.setProcess(found->process);
    }
    context.reply();
    co_return;
  }

  // The caller's channel closed: its locks go, and its waiting calls finish unanswered.
  void end() {
    ended_ = true;
    state_->release(this);
  }

private:
  // [start, start + length), with a length of zero reaching past every offset. False if the end
  // does not fit.
  static bool rangeOf(uint64_t start, uint64_t length, uint64_t &from, uint64_t &to) {
    from = start;
    if (!length) {
      to = RangeLocks::kForever;
      return true;
    }
    to = start + length;
    return to > start;
  }

  static RangeLocks::Kind kindOf(::LockKind kind) {
    switch (kind) {
    case ::LockKind::SHARED:
      return RangeLocks::Kind::kShared;
    case ::LockKind::EXCLUSIVE:
      return RangeLocks::Kind::kExclusive;
    default:
      return RangeLocks::Kind::kNone;
    }
  }

  base::Executor &executor_;
  std::shared_ptr<LockState> state_;
  uint64_t process_ = 0;
  bool ended_ = false;
};

// Every FileLocks channel a file system serves and has not yet reaped. Reaped when the next one
// opens, since a finished server can still have calls in flight.
class LockChannels {
public:
  // Serves a new FileLocks channel on `state` and returns the caller's end.
  ChannelHandle serve(base::Executor &executor, std::shared_ptr<LockState> state,
                      uint64_t process) {
    std::erase_if(served_, [](const Served &channel) {
      return channel.server->finished() && channel.server->idle();
    });

    auto service = std::make_unique<LockService>(executor, std::move(state), process);
    auto pair = base::Channel::create();
    auto server =
        std::make_unique<rpc::FileLocks::Server>(executor, std::move(pair.second), *service);
    server->onEnded([](void *served) { static_cast<LockService *>(served)->end(); }, service.get());
    server->start();

    served_.push_back({std::move(service), std::move(server)});
    return pair.first.release();
  }

private:
  // The server is declared after its service so it is destroyed first.
  struct Served {
    std::unique_ptr<LockService> service;
    std::unique_ptr<rpc::FileLocks::Server> server;
  };

  std::vector<Served> served_;
};
} // namespace desktop::filesystem
