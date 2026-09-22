/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// How long to wait before walking again after a watch failed for a reason that walking again does
// not fix by itself, such as a service that is not answering.
constexpr uint64_t kRetryDelay = 1000000;

// What following one directory ended with.
enum class Outcome {
  // Walk again from the root: the next component appeared, or the directory went.
  kWalk,

  // The same, after kRetryDelay.
  kRetry,

  // Nothing further will be reported: the watch was destroyed, or the path is somewhere that
  // cannot change.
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

void closeOpened(const Opened &opened) {
  if (opened.file.isValid()) {
    base::handleClose(opened.file);
  }
  if (opened.directory.isValid()) {
    base::handleClose(opened.directory);
  }
}

} // namespace

struct PathWatch::State {
  State(base::Executor &running, std::string following, Changed calling, uint64_t settling)
      : executor(running), path(std::move(following)), changed(std::move(calling)),
        settle(settling), timer(base::TimerRef::create()) {}

  base::Executor &executor;
  std::string path;
  Changed changed;
  uint64_t settle;

  // Set by the destructor. Everything below checks it after each wait, because the watch can be
  // destroyed while this waits and from inside `changed`.
  bool stopped = false;

  // What paths are walked from, held for as long as this follows one.
  ChannelHandle rootChannel;
  uint64_t rootDevice = 0;
  std::unique_ptr<base::rpc::Client> rootTransport;
  std::unique_ptr<rpc::Directory::Client> root;

  // The transport a watch is outstanding on, so that the destructor can cancel it.
  base::rpc::Client *watching = nullptr;

  base::Timer timer;

  // Waits on the timer, which the destructor fires early.
  base::Async<bool> pause(uint64_t microseconds) {
    timer.set(kSystemCallTimerRelative, microseconds);
    (void)co_await base::Awaitable(executor, timer.handle());
    co_return !stopped;
  }

  // Calls back, and answers whether following should go on. The callback may destroy the watch.
  bool notify() {
    changed();
    return !stopped;
  }
};

namespace {

base::Async<Outcome> follow(PathWatch::State &state, rpc::Directory::Client &directory,
                            const std::vector<std::string> &components, size_t depth);

// Walks to the deepest directory on the way to the path's last component, watches it, and walks
// again whenever that stops being the right directory to watch.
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

  if (components.empty() || (following.path.front() != '/')) {
    base::logWarning("%s is not an absolute path to something, so there is nothing to follow.",
                     following.path.c_str());
    co_return;
  }

  if (auto status = openRoot(following.rootChannel, following.rootDevice);
      status != SystemCallError::kSuccess) {
    base::logWarning("Following %s needs the namespace, which answered %ld.",
                     following.path.c_str(), static_cast<long>(status));
    co_return;
  }

  following.rootTransport = std::make_unique<base::rpc::Client>(
      following.executor, following.rootChannel, rpc::Directory::kInterfaceId);
  following.root = std::make_unique<rpc::Directory::Client>(*following.rootTransport);
  following.rootTransport->start();

  auto last = components.size() - 1;
  while (!following.stopped) {
    // The deepest directory that is there, which is the root when nothing below it is.
    auto depth = last;
    ChannelHandle held;
    for (; depth > 0; --depth) {
      auto opened = co_await openPath(following.executor, *following.root,
                                      prefixOf(components, depth), following.rootDevice);
      if (opened.ok() && opened.directory.isValid() && !opened.file.isValid()) {
        held = opened.directory;
        break;
      }
      closeOpened(opened);
      if (following.stopped) {
        break;
      }
    }

    if (following.stopped) {
      if (held.isValid()) {
        base::handleClose(held);
      }
      break;
    }

    auto outcome = Outcome::kStop;
    if (held.isValid()) {
      base::rpc::Client transport(following.executor, held, rpc::Directory::kInterfaceId);
      rpc::Directory::Client directory(transport);
      transport.start();

      following.watching = &transport;
      outcome = co_await follow(following, directory, components, depth);
      following.watching = nullptr;

      transport.stop();
      base::handleClose(held);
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

  following.rootTransport->stop();
  base::handleClose(following.rootChannel);
}

// Watches one directory: the one holding the path's last component when `depth` is that
// component's index, and otherwise a directory the path has not reached yet, for the next one.
base::Async<Outcome> follow(PathWatch::State &state, rpc::Directory::Client &directory,
                            const std::vector<std::string> &components, size_t depth) {
  auto &executor = state.executor;
  auto &root = *state.root;
  const auto &stopped = state.stopped;
  const auto &next = components[depth];
  auto last = depth == components.size() - 1;

  // The count first and what the path names second, so that a change between the two is one the
  // watch below reports.
  auto described = co_await directory.infoRequest().send();
  if (stopped) {
    co_return Outcome::kStop;
  }
  if (!described.ok()) {
    co_return Outcome::kRetry;
  }
  auto seen = described.results().getChanges();

  if (!last) {
    // Made between the walk and the count, which no change after the count will report.
    auto opened =
        co_await openPath(executor, root, prefixOf(components, depth + 1), state.rootDevice);
    auto reached = opened.ok() && opened.directory.isValid();
    closeOpened(opened);
    if (stopped) {
      co_return Outcome::kStop;
    }
    if (reached) {
      co_return Outcome::kWalk;
    }
  } else if (!state.notify()) {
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

      // The directory, or its volume, went. What the path named went with it, and walking again
      // finds where to wait for it to come back.
      if ((status == SystemCallError::kNotFound) || (status == SystemCallError::kCanceled)) {
        co_return (last && !state.notify()) ? Outcome::kStop : Outcome::kWalk;
      }

      co_return Outcome::kRetry;
    }

    auto results = answered.results();
    seen = results.getCount();

    auto relevant = !results.getComplete();
    for (auto change : results.getChanges()) {
      relevant = relevant || filesystem::sameName(change.getName().cStr(), next);
    }

    if (!relevant) {
      continue;
    }

    if (!last) {
      co_return Outcome::kWalk;
    }

    // Changes that arrive while this settles are covered by the call after it, so the count is
    // taken again rather than having the next watch report them a second time.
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

PathWatch::PathWatch(base::Executor &executor, std::string path, Changed changed, uint64_t settle)
    : state_(std::make_shared<State>(executor, std::move(path), std::move(changed), settle)) {
  executor.spawn(run(state_));
}

PathWatch::~PathWatch() {
  state_->stopped = true;

  // Each of these resumes whatever the coroutine is waiting on, which then sees `stopped`. The
  // coroutine holds the state, so what it resumes into is still there.
  if (state_->watching) {
    state_->watching->stop();
  }
  if (state_->rootTransport) {
    state_->rootTransport->stop();
  }
  state_->timer.set(kSystemCallTimerRelative, 0);
}

} // namespace desktop::vfs
