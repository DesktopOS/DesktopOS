/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Path walking
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/vfs.h>

#include <algorithm>
#include <base/handle.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <filesystem/mode.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::vfs {
namespace {

// The maximum number of symbolic links one walk follows. The exact number does not matter; there
// must be a limit, or a self-referencing link would walk forever.
constexpr unsigned kMaximumFollows = 16;

// Splits a path into components, or returns false if it is not walkable.
//
// Owned strings rather than views, since following a link rewrites the remaining components with
// text that does not outlive the call that read it.
bool components(std::string_view path, std::vector<std::string> &into) {
  size_t at = 0;
  while (at < path.size()) {
    auto end = path.find('/', at);
    if (end == std::string_view::npos) {
      end = path.size();
    }

    auto name = path.substr(at, end - at);
    at = end + 1;

    if (name.empty()) {
      continue;
    }

    if ((name == ".") || (name == "..")) {
      return false;
    }

    into.push_back(std::string(name));
  }

  return true;
}

// A name's link target, or empty if it is not a link.
//
// Not an error: every walk that finds a component it cannot open as a directory asks this, and
// almost always about an ordinary file. See Directory.readLink.
base::Async<std::string> linkTarget(rpc::Directory::Client &at, const std::string &name) {
  auto request = at.readLinkRequest();
  request.setName(name.c_str());

  auto answer = co_await request.send();
  co_return answer.ok() ? std::string(answer.results().getTarget().cStr()) : std::string();
}

// Appends a link target's components to `names`, the directories it is relative to: "." is
// dropped, and ".." drops the directory before it, but never climbs above the walk's root, as "/.."
// does not. Returns the fewest of the original `names` left standing.
//
// Lexical, which is only right because a walk passes these the components it has already opened
// as directories: none of them is a link, so the directory before one is its parent.
size_t appendTarget(std::vector<std::string> &names, std::string_view target) {
  auto kept = names.size();
  size_t at = 0;
  while (at < target.size()) {
    auto end = target.find('/', at);
    if (end == std::string_view::npos) {
      end = target.size();
    }

    auto name = target.substr(at, end - at);
    at = end + 1;

    if (name.empty() || (name == ".")) {
      continue;
    }

    if (name == "..") {
      if (!names.empty()) {
        names.pop_back();
        kept = std::min(kept, names.size());
      }
      continue;
    }

    names.push_back(std::string(name));
  }

  return kept;
}

// Replaces the component at `index` with the link's target.
//
// A relative target is relative to the link's directory, whose components are the `index` before
// it. A target with a leading slash is walked from the caller's starting root rather than from the
// link's directory, so absolute links mean the same thing wherever they are.
//
// `restart` says the walk must start again from its root, at index zero, rather than go on from the
// link's directory: for an absolute target, one whose ".." climbed out of that directory, and one
// leaving nothing to open after it (a link to "."). Then `names` may be empty, meaning the root
// itself. False when the follow limit is reached.
bool follow(std::vector<std::string> &names, size_t &index, const std::string &target,
            unsigned &follows, bool &restart) {
  if (++follows > kMaximumFollows) {
    return false;
  }

  auto absolute = !target.empty() && (target.front() == '/');

  std::vector<std::string> rebuilt;
  if (!absolute) {
    rebuilt.assign(names.begin(), names.begin() + static_cast<long>(index));
  }

  auto kept = appendTarget(rebuilt, target);
  rebuilt.insert(rebuilt.end(), names.begin() + static_cast<long>(index) + 1, names.end());

  restart = absolute || (kept < index) || (rebuilt.size() <= index);
  names = std::move(rebuilt);
  index = restart ? 0 : index;
  return true;
}
} // namespace

// Opens names [from, to) as directories with one Directory.walk, rather than an openDirectory each,
// when there are at least two: the number opened, with the last one's channel in `directory`. Zero
// when it opened none, and then the caller takes the name at `from` a call at a time, which says
// why. A directory that does not walk turns `walks` off for the rest of the walk, so it is asked
// once. `stopped` is where the last walk stopped, which is not asked again. See
// services/files.md#walking-a-path.
static base::Async<size_t> walkMany(rpc::Directory::Client &at,
                                    const std::vector<std::string> &names, size_t from, size_t to,
                                    base::Channel &directory, uint64_t &device, bool &walks,
                                    size_t &stopped) {
  if (!walks || (to < from + 2) || (from == stopped)) {
    co_return 0;
  }

  auto request = at.walkRequest();
  auto list = request.initNames(static_cast<unsigned>(to - from));
  for (size_t index = from; index < to; ++index) {
    list.set(static_cast<unsigned>(index - from), names[index].c_str());
  }

  auto answer = co_await request.send();
  if (!answer.ok()) {
    walks = false;
    co_return 0;
  }

  auto consumed = std::min<size_t>(answer.results().getConsumed(), to - from);
  if (!consumed || !answer.handles.directory.valid()) {
    stopped = from;
    co_return 0;
  }

  if (consumed < to - from) {
    stopped = from + consumed;
  }
  if (auto changed = answer.results().getDevice()) {
    device = changed;
  }
  directory = answer.handles.directory.take();
  co_return consumed;
}

// A client for a directory opened on the way: on `executor`, or blocking without one.
static std::unique_ptr<base::rpc::Client> connect(base::Executor *executor, base::Channel channel) {
  auto transport = executor ? std::make_unique<base::rpc::Client>(*executor, std::move(channel),
                                                                  rpc::Directory::kInterfaceId)
                            : std::make_unique<base::rpc::Client>(std::move(channel),
                                                                  rpc::Directory::kInterfaceId);
  transport->start();
  return transport;
}

// openPath on an executor, or blocking with none, in which case nothing it awaits suspends.
static base::Async<Opened> walkPath(base::Executor *executor, rpc::Directory::Client &from,
                                    std::string_view path, uint64_t device, bool followLast,
                                    const Resume *resume = nullptr) {
  Opened opened;
  opened.device = resume ? resume->device : device;

  std::vector<std::string> names;
  if (!components(path, names)) {
    opened.status = SystemCallError::kInvalid;
    co_return opened;
  }

  // A path naming nothing beyond the start. The only possible answer is a handle the caller already
  // holds, and duplicating it was not what was asked.
  if (names.empty()) {
    opened.status = SystemCallError::kInvalid;
    co_return opened;
  }

  // The transport for each directory opened along the way, kept until the walk ends: a Client is
  // read by a detached coroutine holding a reference, and stopping it is not the same as it having
  // stopped.
  std::vector<std::unique_ptr<base::rpc::Client>> walked;
  std::vector<std::unique_ptr<rpc::Directory::Client>> clients;

  auto *at = resume ? resume->directory : &from;
  unsigned follows = 0;
  bool followedLast = false;
  auto walks = true;
  size_t stopped = SIZE_MAX;

  for (size_t index = resume ? resume->depth : 0; index < names.size();) {
    // The directories before the last name, in one call where the file system walks.
    if (index + 1 < names.size()) {
      base::Channel reached;
      auto consumed = co_await walkMany(*at, names, index, names.size() - 1, reached, opened.device,
                                        walks, stopped);
      if (consumed) {
        walked.push_back(connect(executor, std::move(reached)));
        clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
        at = clients.back().get();
        index += consumed;
        continue;
      }
    }

    std::string name = names[index];
    bool restart = false;

    // The last component can be either kind. Try a file first and fall back to a directory, so a
    // path naming a directory returns one rather than failing.
    if (index + 1 == names.size()) {
      auto request = at->openRequest();
      request.setName(name.c_str());

      auto file = co_await request.send();
      if (file.ok()) {
        opened.status = SystemCallError::kSuccess;
        if (file.results().getStream()) {
          opened.stream = file.handles.file.take();
          opened.modified = file.results().getModified();
          opened.inode = file.results().getInode();
          opened.mode = file.results().getMode();
        } else if (file.results().getSocket()) {
          opened.socket = true;
          opened.modified = file.results().getModified();
          opened.inode = file.results().getInode();
          opened.mode = file.results().getMode();
        } else {
          opened.file = file.handles.file.take();
        }
        if (auto changed = file.results().getDevice()) {
          opened.device = changed;
        }
        break;
      }

      auto directoryRequest = at->openDirectoryRequest();
      directoryRequest.setName(name.c_str());

      auto directory = co_await directoryRequest.send();
      if (directory.ok()) {
        opened.status = SystemCallError::kSuccess;
        opened.directory = directory.handles.directory.take();
        if (auto changed = directory.results().getDevice()) {
          opened.device = changed;
        }
        for (const auto &component : names) {
          opened.path += '/';
          opened.path += component;
        }
        break;
      }

      // Neither a file nor a directory, but present: it must be a link. This costs nothing on
      // ordinary paths, since directories were handled above and missing names return a different
      // error than kInvalid.
      opened.status = directory.status();
      if (opened.status == SystemCallError::kInvalid) {
        auto request = at->readLinkRequest();
        request.setName(name.c_str());
        auto link = co_await request.send();
        if (link.ok()) {
          auto target = std::string(link.results().getTarget().cStr());
          if (!followLast) {
            opened.status = SystemCallError::kSuccess;
            opened.symbolic = true;
            opened.target = std::move(target);
            opened.modified = link.results().getModified();
            opened.readOnly = link.results().getReadOnly();
            opened.inode = link.results().getInode();
            opened.mode = filesystem::kLinkMode;
            break;
          }

          // Only the first: the path's own last component stays last while earlier links are
          // followed, and whatever is last after following it came from its target.
          if (!followedLast) {
            followedLast = true;
            opened.followed = target;
          }

          if (!follow(names, index, target, follows, restart)) {
            opened.status = SystemCallError::kTooManyLinks;
            break;
          }

          if (restart) {
            at = &from;
            opened.device = device;
          }

          continue;
        }
      }

      break;
    }

    auto request = at->openDirectoryRequest();
    request.setName(name.c_str());

    auto step = co_await request.send();
    if (!step.ok()) {
      opened.status = step.status();

      // An intermediate component that exists but is not a directory. A link is followed; anything
      // else is an error.
      if (opened.status == SystemCallError::kInvalid) {
        auto target = co_await linkTarget(*at, name);
        if (!target.empty()) {
          if (!follow(names, index, target, follows, restart)) {
            opened.status = SystemCallError::kTooManyLinks;
            break;
          }

          if (restart) {
            at = &from;
            opened.device = device;
          }

          continue;
        }
      }

      break;
    }

    if (auto changed = step.results().getDevice()) {
      opened.device = changed;
    }

    auto transport = connect(executor, step.handles.directory.take());

    // Kept alive, since `at` refers to it for the rest of the walk.
    walked.push_back(std::move(transport));
    clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
    at = clients.back().get();
    ++index;
  }

  // Close every intermediate directory, so a walk costs one handle rather than one per component.
  for (auto &transport : walked) {
    transport->close();
  }

  co_return opened;
}
// One walk to a path's parent, following links on the way but not a final one. `resolved` receives
// the parent's components with the links passed through replaced by their targets, which is what a
// relative link in it is relative to.
static base::Async<Parent> openParentOnce(base::Executor *executor, rpc::Directory::Client &from,
                                          std::string_view path, uint64_t device,
                                          std::vector<std::string> &resolved) {
  Parent parent;
  parent.device = device;

  std::vector<std::string> names;
  if (!components(path, names) || names.empty()) {
    parent.status = SystemCallError::kInvalid;
    co_return parent;
  }

  parent.name = names.back();
  names.pop_back();

  std::vector<std::unique_ptr<base::rpc::Client>> walked;
  std::vector<std::unique_ptr<rpc::Directory::Client>> clients;

  auto *at = &from;
  unsigned follows = 0;

  // One component, or a link on the way that led back to the start, leaves the directory the walk
  // started from. Nothing is returned for it, since the caller already holds it.
  if (names.empty()) {
    parent.status = SystemCallError::kSuccess;
  }

  auto walks = true;
  size_t stopped = SIZE_MAX;
  for (size_t index = 0; index < names.size();) {
    // Every directory to the parent, in one call where the file system walks. The last is returned
    // without a client, as below.
    {
      base::Channel reached;
      auto consumed = co_await walkMany(*at, names, index, names.size(), reached, parent.device,
                                        walks, stopped);
      if (consumed && (index + consumed == names.size())) {
        parent.status = SystemCallError::kSuccess;
        parent.directory = std::move(reached);
        break;
      }
      if (consumed) {
        walked.push_back(connect(executor, std::move(reached)));
        clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
        at = clients.back().get();
        index += consumed;
        continue;
      }
    }

    std::string name = names[index];
    bool restart = false;

    auto request = at->openDirectoryRequest();
    request.setName(name.c_str());

    auto step = co_await request.send();
    if (!step.ok()) {
      parent.status = step.status();

      // Links are followed on the way to the parent, as in openPath, so creating a file at a path
      // and reading from that path reach the same place.
      if (parent.status == SystemCallError::kInvalid) {
        auto target = co_await linkTarget(*at, name);
        if (!target.empty()) {
          if (!follow(names, index, target, follows, restart)) {
            parent.status = SystemCallError::kTooManyLinks;
            break;
          }

          if (restart) {
            at = &from;
            parent.device = device;
            if (names.empty()) {
              parent.status = SystemCallError::kSuccess;
            }
          }

          continue;
        }
      }

      break;
    }

    if (auto changed = step.results().getDevice()) {
      parent.device = changed;
    }

    // No client is started on the last directory. It is returned, and the caller builds its own
    // client over it; a client started here would be a second reader on the channel, and the two
    // would take each other's replies. Earlier directories are only opened to reach the next, so
    // they do get clients.
    if (index + 1 == names.size()) {
      parent.status = SystemCallError::kSuccess;
      parent.directory = step.handles.directory.take();
      break;
    }

    auto transport = connect(executor, step.handles.directory.take());

    walked.push_back(std::move(transport));
    clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
    at = clients.back().get();
    ++index;
  }

  // Close every directory passed through, as openPath does.
  for (auto &transport : walked) {
    transport->close();
  }

  resolved = std::move(names);
  co_return parent;
}

static base::Async<Parent> walkParent(base::Executor *executor, rpc::Directory::Client &from,
                                      std::string_view path, uint64_t device, bool followLast) {
  std::string current(path);

  for (unsigned follows = 0;; ++follows) {
    std::vector<std::string> resolved;
    auto parent = co_await openParentOnce(executor, from, current, device, resolved);
    if (!followLast || !parent.ok()) {
      co_return parent;
    }

    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Directory::Client> owned;
    auto *at = &from;
    if (parent.directory.valid()) {
      transport = connect(executor, std::move(parent.directory));
      owned = std::make_unique<rpc::Directory::Client>(*transport);
      at = owned.get();
    }

    auto request = at->readLinkRequest();
    request.setName(parent.name.c_str());
    auto linked = co_await request.send();
    if (!linked.ok()) {
      // Not a link, so the parent stands, and its directory goes back to the caller.
      if (transport) {
        parent.directory = transport->take();
      }
      co_return parent;
    }

    auto target = std::string(linked.results().getTarget().cStr());
    if (transport) {
      transport->close();
    }

    if ((follows + 1 == kMaximumFollows) || target.empty()) {
      parent.status = SystemCallError::kTooManyLinks;
      co_return parent;
    }

    // The target in place of the link, relative to the parent the walk actually reached, and walked
    // again from the root. That re-walks the links on the way, but keeps this independent of the
    // temporary clients above.
    if (target.front() == '/') {
      resolved.clear();
    }
    appendTarget(resolved, target);

    current.clear();
    for (const auto &name : resolved) {
      current += '/';
      current += name;
    }
  }
}
base::Async<Opened> openPath(base::Executor &executor, rpc::Directory::Client &from,
                             std::string_view path, uint64_t device, bool followLast) {
  return walkPath(&executor, from, path, device, followLast);
}

Opened openPath(rpc::Directory::Client &from, std::string_view path, uint64_t device,
                bool followLast, const Resume *resume) {
  return walkPath(nullptr, from, path, device, followLast, resume).wait();
}

base::Async<Parent> openParent(base::Executor &executor, rpc::Directory::Client &from,
                               std::string_view path, uint64_t device, bool followLast) {
  return walkParent(&executor, from, path, device, followLast);
}

Parent openParent(rpc::Directory::Client &from, std::string_view path, uint64_t device,
                  bool followLast) {
  return walkParent(nullptr, from, path, device, followLast).wait();
}
} // namespace desktop::vfs
