/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Following a path
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/handle.h>
#include <base/log.h>
#include <base/pathwatch.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vfs.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/name.h>
#include <utility>
#include <vector>

namespace desktop::vfs {
namespace {

// How long to wait before walking again after a watch fails for a reason a new walk will not fix,
// such as a service that is not answering.
constexpr uint64_t kRetryDelay = 1000000;

// How following one directory ended.
enum class Outcome {
  // Walk again from the root: the next component appeared, or the directory was removed.
  kWalk,

  // Like kWalk, after kRetryDelay.
  kRetry,

  // Nothing further will be reported: the watch was destroyed, or the path cannot change.
  kStop,
};

std::string prefixOf(const std::vector<std::string> &components, size_t count) {
  std::string path;
  for (size_t index = 0; index < count; ++index) {
    path += "/";
    path += components[index];
  }
  return path;
}

} // namespace

struct PathWatch::State {
  State(base::Executor &running, std::string following, Changed calling, uint64_t settling,
        Scope reporting)
      : executor(running), path(std::move(following)), changed(std::move(calling)),
        settle(settling), scope(reporting), timer(base::TimerRef::create()) {}

  base::Executor &executor;
  std::string path;
  Changed changed;
  uint64_t settle;
  Scope scope;

  // Set by the destructor. Checked after each wait, since the watch can be destroyed during a wait
  // or from inside `changed`.
  bool stopped = false;

  // Whether to call back at the next directory found to watch, even one above the path's own: at
  // the start, and after losing the path's own directory.
  bool owed = true;

  // The root paths are walked from, open while following.
  uint64_t rootDevice = 0;
  std::unique_ptr<base::rpc::Client> rootTransport;
  std::unique_ptr<rpc::Directory::Client> root;

  // The transport with an outstanding watch, so the destructor can cancel it.
  base::rpc::Client *watching = nullptr;

  base::Timer timer;

  // Waits on the timer, which the destructor fires early.
  base::Async<bool> pause(uint64_t microseconds) {
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await base::Awaitable(executor, timer.handle());
    co_return !stopped;
  }

  // Calls back and returns whether to keep following. The callback may destroy the watch.
  bool notify() {
    owed = false;
    changed();
    return !stopped;
  }
};

namespace {

base::Async<Outcome> follow(PathWatch::State &state, rpc::Directory::Client &directory,
                            const std::vector<std::string> &components, size_t depth);

// Walks to the deepest existing directory on the way to the path's last component, watches it, and
// walks again whenever it is no longer the right directory to watch.
base::Task run(std::shared_ptr<PathWatch::State> state) {
  auto &following = *state;

  std::vector<std::string> components;
  for (size_t start = 0; start < following.path.size();) {
    auto end = following.path.find('/', start);
    if (end == std::string::npos) {
      end = following.path.size();
    }
    if (end > start) {
      components.push_back(following.path.substr(start, end - start));
    }
    start = end + 1;
  }

  // Following a directory's contents is following an unnamed last component inside it, which any
  // change matches. No component of a path is empty, so it cannot be mistaken for a name.
  if (following.scope == PathWatch::Scope::kContents && !following.path.empty() &&
      following.path.front() == '/') {
    components.emplace_back();
  }

  if (components.empty() || (following.path.front() != '/')) {
    base::logWarning("%s is not an absolute path; not following it.", following.path.c_str());
    co_return;
  }

  base::Channel rootChannel;
  if (auto status = openRoot(rootChannel, following.rootDevice);
      status != SystemCallError::kSuccess) {
    base::logWarning("Cannot follow %s: the namespace returned %ld.", following.path.c_str(),
                     static_cast<long>(status));
    co_return;
  }

  following.rootTransport = std::make_unique<base::rpc::Client>(
      following.executor, std::move(rootChannel), rpc::Directory::kInterfaceId);
  following.root = std::make_unique<rpc::Directory::Client>(*following.rootTransport);
  following.rootTransport->start();

  auto last = components.size() - 1;
  while (!following.stopped) {
    // The deepest directory that exists, which is the root when nothing below it does.
    auto depth = last;
    base::Channel held;
    for (; depth > 0; --depth) {
      auto opened = co_await openPath(following.executor, *following.root,
                                      prefixOf(components, depth), following.rootDevice);
      if (opened.ok() && opened.directory.valid() && !opened.file.valid()) {
        held = std::move(opened.directory);
        break;
      }
      if (following.stopped) {
        break;
      }
    }

    if (following.stopped) {
      break;
    }

    auto outcome = Outcome::kStop;
    if (held.valid()) {
      base::rpc::Client transport(following.executor, std::move(held),
                                  rpc::Directory::kInterfaceId);
      rpc::Directory::Client directory(transport);
      transport.start();

      following.watching = &transport;
      outcome = co_await follow(following, directory, components, depth);
      following.watching = nullptr;

      transport.close();
    } else {
      following.watching = following.rootTransport.get();
      outcome = co_await follow(following, *following.root, components, depth);
      following.watching = nullptr;
    }

    if ((outcome == Outcome::kStop) ||
        ((outcome == Outcome::kRetry) && !co_await following.pause(kRetryDelay))) {
      break;
    }
  }

  following.rootTransport->close();
}

// Watches one directory: the one holding the path's last component when `depth` is that component's
// index, and otherwise a directory the path has not reached yet, waiting for the next component.
base::Async<Outcome> follow(PathWatch::State &state, rpc::Directory::Client &directory,
                            const std::vector<std::string> &components, size_t depth) {
  auto &executor = state.executor;
  auto &root = *state.root;
  const auto &stopped = state.stopped;
  const auto &next = components[depth];
  auto last = depth == components.size() - 1;

  // Read the count first and the path's target second, so a change between the two is reported by
  // the watch below.
  auto described = co_await directory.infoRequest().send();
  if (stopped) {
    co_return Outcome::kStop;
  }
  if (!described.ok()) {
    co_return Outcome::kRetry;
  }
  auto seen = described.results().getChanges();

  if (!last) {
    // Opened between the walk and the count, so no change after the count will be missed.
    auto opened =
        co_await openPath(executor, root, prefixOf(components, depth + 1), state.rootDevice);
    auto reached = opened.ok() && opened.directory.valid();
    if (stopped) {
      co_return Outcome::kStop;
    }
    if (reached) {
      co_return Outcome::kWalk;
    }
  }

  // Called back after the count, so whatever the caller then reads, a later change is reported. A
  // path that is not there is reported once, since it may have gone after the caller last read it.
  if ((last || state.owed) && !state.notify()) {
    co_return Outcome::kStop;
  }

  for (;;) {
    auto request = directory.watchRequest();
    request.setSeen(seen);

    auto answered = co_await request.send();
    if (stopped) {
      co_return Outcome::kStop;
    }

    if (!answered.ok()) {
      auto status = answered.status();

      // A directory that cannot change holds a path that cannot either.
      if (status == SystemCallError::kNoCall) {
        co_return Outcome::kStop;
      }

      // Changes to the path's target are no longer reported, so the caller hears once they are
      // again, or once the target is found to be gone.
      state.owed = state.owed || last;

      // The directory or its volume was removed, and the path's target with it. Walking again finds
      // where to wait for it to return.
      if ((status == SystemCallError::kNotFound) || (status == SystemCallError::kCanceled) ||
          (status == SystemCallError::kPeerClosed)) {
        co_return Outcome::kWalk;
      }

      co_return Outcome::kRetry;
    }

    auto results = answered.results();
    seen = results.getCount();

    auto relevant = !results.getComplete();
    for (auto change : results.getChanges()) {
      relevant = relevant || next.empty() || filesystem::sameName(change.getName().cStr(), next);
    }

    if (!relevant) {
      continue;
    }

    if (!last) {
      co_return Outcome::kWalk;
    }

    // Changes arriving while this settles are covered by the next call, so the count is read again
    // rather than having the next watch report them twice.
    if (state.settle) {
      if (!co_await state.pause(state.settle)) {
        co_return Outcome::kStop;
      }

      auto recounted = co_await directory.infoRequest().send();
      if (stopped) {
        co_return Outcome::kStop;
      }
      if (recounted.ok()) {
        seen = recounted.results().getChanges();
      }
    }

    if (!state.notify()) {
      co_return Outcome::kStop;
    }
  }
}

} // namespace

PathWatch::PathWatch(base::Executor &executor, std::string path, Changed changed, uint64_t settle,
                     Scope scope)
    : state_(
          std::make_shared<State>(executor, std::move(path), std::move(changed), settle, scope)) {
  executor.spawn(run(state_));
}

PathWatch::~PathWatch() {
  state_->stopped = true;

  // Each of these resumes whatever the coroutine is waiting on, which then sees `stopped`. The
  // coroutine holds the state, so it remains valid.
  if (state_->watching) {
    state_->watching->stop();
  }
  if (state_->rootTransport) {
    state_->rootTransport->stop();
  }
  state_->timer.setAfter(std::chrono::microseconds(0));
}

} // namespace desktop::vfs
