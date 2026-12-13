/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Watching the directories Linux holds
 *   Desktop Machines Service
 **********************************************************/
#include "watcher.h"
#include <base/executor.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vfs.h>
#include <chrono>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <thread>
#include <unordered_map>
#include <utility>

namespace desktop::machines::monitor::virtio {
namespace {

// How long to wait before watching again after a watch failed for a reason that may pass, such as a
// file system service that restarted.
constexpr auto kRetryDelay = std::chrono::seconds(1);

// One directory watched.
struct Watch {
  uint64_t id = 0;
  std::string path;

  // Set by unwatch. Looked at after each wait.
  bool stopped = false;

  // The directory's transport while it is open, which unwatch stops to end the wait.
  base::rpc::Client *transport = nullptr;
};

enum class Outcome { kStop, kRetry };
} // namespace

struct Watcher::State {
  explicit State(std::function<void(DirectoryEvent)> reporting) : report(std::move(reporting)) {}

  base::Executor executor;
  std::function<void(DirectoryEvent)> report;

  // The root the directories are walked from, opened by the first watch.
  uint64_t rootDevice = 0;
  std::unique_ptr<base::rpc::Client> rootTransport;
  std::unique_ptr<rpc::Directory::Client> root;

  std::unordered_map<uint64_t, std::shared_ptr<Watch>> watches;

  bool openRoot() {
    if (root) {
      return true;
    }
    base::Channel channel;
    if (vfs::openRoot(channel, rootDevice) != SystemCallError::kSuccess) {
      base::logError("The shared folders cannot be watched: the root could not be opened.");
      return false;
    }
    rootTransport = std::make_unique<base::rpc::Client>(executor, std::move(channel),
                                                        rpc::Directory::kInterfaceId);
    root = std::make_unique<rpc::Directory::Client>(*rootTransport);
    rootTransport->start();
    return true;
  }

  void stop(uint64_t id) {
    auto found = watches.find(id);
    if (found == watches.end()) {
      return;
    }
    found->second->stopped = true;
    if (found->second->transport) {
      found->second->transport->stop();
    }
    watches.erase(found);
  }
};

namespace {

// Reports the directory's changes from now on until the watch stops or fails. `again` says the
// directory was watched before, so a change may have been missed.
base::Async<Outcome> follow(Watcher::State &state, Watch &watch, rpc::Directory::Client &directory,
                            bool again) {
  auto described = co_await directory.infoRequest().send();
  if (watch.stopped) {
    co_return Outcome::kStop;
  }
  if (!described.ok()) {
    co_return Outcome::kRetry;
  }
  auto seen = described.results().getChanges();
  if (again) {
    state.report({watch.id, DirectoryEvent::Kind::kChanged, {}, false});
  } else {
    state.report({watch.id, DirectoryEvent::Kind::kWatching, {}, true});
  }

  for (;;) {
    auto request = directory.watchRequest();
    request.setSeen(seen);
    auto answered = co_await request.send();
    if (watch.stopped) {
      co_return Outcome::kStop;
    }
    if (!answered.ok()) {
      auto status = answered.status();

      // A directory that cannot change has nothing more to report, and stays watched.
      if (status == SystemCallError::kNoCall) {
        co_return Outcome::kStop;
      }
      if ((status == SystemCallError::kNotFound) || (status == SystemCallError::kCanceled)) {
        state.report({watch.id, DirectoryEvent::Kind::kEnded, {}, true});
        co_return Outcome::kStop;
      }
      co_return Outcome::kRetry;
    }

    auto results = answered.results();
    seen = results.getCount();
    DirectoryEvent event{watch.id, DirectoryEvent::Kind::kChanged, {}, results.getComplete()};
    for (auto change : results.getChanges()) {
      event.names.push_back({change.getName().cStr(), change.getKind() == ::ChangeKind::CHANGED});
    }
    state.report(std::move(event));
  }
}

base::Task run(std::shared_ptr<Watcher::State> state, std::shared_ptr<Watch> watch) {
  if (!state->openRoot()) {
    state->report({watch->id, DirectoryEvent::Kind::kEnded, {}, true});
    co_return;
  }
  for (auto again = false;; again = true) {
    auto opened =
        co_await vfs::openPath(state->executor, *state->root, watch->path, state->rootDevice);
    if (watch->stopped) {
      co_return;
    }
    if (!opened.ok() || !opened.directory.valid()) {
      state->report({watch->id, DirectoryEvent::Kind::kEnded, {}, true});
      co_return;
    }

    base::rpc::Client transport(state->executor, std::move(opened.directory),
                                rpc::Directory::kInterfaceId);
    rpc::Directory::Client directory(transport);
    transport.start();
    watch->transport = &transport;
    auto outcome = co_await follow(*state, *watch, directory, again);
    watch->transport = nullptr;
    transport.close();
    if ((outcome == Outcome::kStop) || watch->stopped) {
      co_return;
    }

    auto timer = base::TimerRef::create();
    timer.setAfter(kRetryDelay);
    (void)co_await base::Awaitable(state->executor, timer.handle());
    if (watch->stopped) {
      co_return;
    }
  }
}
} // namespace

Watcher::Watcher(std::function<void(DirectoryEvent)> report)
    : state_(std::make_shared<State>(std::move(report))) {
  if (!state_->executor.valid()) {
    base::logError("The shared folders cannot be watched: there is no executor.");
    return;
  }
  std::thread([state = state_] { state->executor.run(); }).detach();
}

Watcher::~Watcher() {
  unwatchAll();
  state_->executor.stop();
}

void Watcher::watch(uint64_t id, std::string path) {
  state_->executor.post([state = state_, id, path = std::move(path)]() mutable {
    state->stop(id);
    auto watch = std::make_shared<Watch>();
    watch->id = id;
    watch->path = std::move(path);
    state->watches[id] = watch;
    state->executor.spawn(run(state, std::move(watch)));
  });
}

void Watcher::unwatch(uint64_t id) {
  state_->executor.post([state = state_, id] { state->stop(id); });
}

void Watcher::unwatchAll() {
  state_->executor.post([state = state_] {
    while (!state->watches.empty()) {
      state->stop(state->watches.begin()->first);
    }
  });
}
} // namespace desktop::machines::monitor::virtio
