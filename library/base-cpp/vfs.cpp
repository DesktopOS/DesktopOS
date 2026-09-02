/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Path walking
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/vfs.h>

#include <base/handle.h>
#include <base/rpc/client.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::vfs {
namespace {

// How many symbolic links one walk will follow before it decides there is no end to them. Sixteen
// is not a meaningful number; the point is that there is one, because a link naming itself would
// otherwise be a walk that never returns.
constexpr unsigned kMaximumFollows = 16;

// Splits a path into the components a walk visits, or answers false for one this will not walk.
//
// Owned strings rather than views into the path, because following a link rewrites the components
// that are left and the text it rewrites them with does not outlive the call that read it.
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

// What a name is a link to, or empty for a name that is not one.
//
// Not a failure: every walk that meets a component it cannot open as a directory asks this, and
// almost every one of them is asking about an ordinary file. See the note on Directory.readLink.
base::Async<std::string> linkTarget(rpc::Directory::Client &at, const std::string &name) {
  auto request = at.readLinkRequest();
  request.setName(name.c_str());

  auto answer = co_await request.send();
  co_return answer.ok() ? std::string(answer.results().getTarget().cStr()) : std::string();
}

// Replaces the component at `index` with what the link there named.
//
// A target with a leading slash is walked from the root the caller started at rather than from
// where the link was found, which is what makes an absolute link mean the same thing wherever it
// sits. False is a walk that has followed enough of them.
bool follow(std::vector<std::string> &names, size_t &index, const std::string &target,
            unsigned &follows, bool &restart) {
  if (++follows > kMaximumFollows) {
    return false;
  }

  std::vector<std::string> inside;
  if (!components(target, inside)) {
    return false;
  }

  restart = !target.empty() && (target.front() == '/');

  std::vector<std::string> rebuilt;
  if (!restart) {
    rebuilt.assign(names.begin(), names.begin() + static_cast<long>(index));
  }

  rebuilt.insert(rebuilt.end(), inside.begin(), inside.end());
  rebuilt.insert(rebuilt.end(), names.begin() + static_cast<long>(index) + 1, names.end());

  names = std::move(rebuilt);
  index = restart ? 0 : index;
  return !names.empty();
}
} // namespace

base::Async<Opened> openPath(base::Executor &executor, rpc::Directory::Client &from,
                             std::string_view path, uint64_t device, bool followLast) {
  Opened opened;
  opened.device = device;

  std::vector<std::string> names;
  if (!components(path, names)) {
    opened.status = SystemCallError::kInvalid;
    co_return opened;
  }

  // A path that names nothing beyond where it started. There is no handle to answer with that the
  // caller does not already hold, and duplicating theirs would be answering a question they did not
  // ask.
  if (names.empty()) {
    opened.status = SystemCallError::kInvalid;
    co_return opened;
  }

  // The transport for each directory opened along the way. Kept until the walk ends, because a
  // Client is read by a detached coroutine holding a reference to it and stopping one is not the
  // same as it having stopped.
  std::vector<std::unique_ptr<base::rpc::Client>> walked;
  std::vector<std::unique_ptr<rpc::Directory::Client>> clients;
  std::vector<ChannelHandle> passed;

  auto *at = &from;
  unsigned follows = 0;

  for (size_t index = 0; index < names.size();) {
    std::string name = names[index];
    bool restart = false;

    // The last component is where the walk ends, and a caller may have wanted either kind. Ask for
    // a file first and take a directory when there is no such file, so that a path naming a
    // directory answers with one rather than failing.
    if (index + 1 == names.size()) {
      auto request = at->openRequest();
      request.setName(name.c_str());

      auto file = co_await request.send();
      if (file.ok()) {
        opened.status = SystemCallError::kSuccess;
        opened.file = file.handles.file;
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
        opened.directory = directory.handles.directory;
        if (auto changed = directory.results().getDevice()) {
          opened.device = changed;
        }
        break;
      }

      // Neither a file nor a directory, and the name is there: a link is what is left. This costs
      // nothing on the ordinary paths, because a directory answered above and a name that is not
      // there said so rather than kInvalid.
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
            break;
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

      // A component in the middle that is there and is not a directory. A link is followed and
      // anything else is the error it already was.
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

    auto transport = std::make_unique<base::rpc::Client>(executor, step.handles.directory,
                                                         rpc::Directory::kInterfaceId);
    transport->start();

    // Held rather than constructed on the stack: `at` names it for the rest of the walk.
    walked.push_back(std::move(transport));
    passed.push_back(step.handles.directory);
    clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
    at = clients.back().get();
    ++index;
  }

  // Every intermediate directory is closed behind the walk. Only what the last component named is
  // handed back, which is what makes a walk cost one handle rather than one per component.
  for (auto &transport : walked) {
    transport->stop();
  }

  for (auto channel : passed) {
    base::handleClose(channel);
  }

  co_return opened;
}
static base::Async<Parent> openParentOnce(base::Executor &executor, rpc::Directory::Client &from,
                                          std::string_view path, uint64_t device) {
  Parent parent;
  parent.device = device;

  std::vector<std::string> names;
  if (!components(path, names) || names.empty()) {
    parent.status = SystemCallError::kInvalid;
    co_return parent;
  }

  parent.name = names.back();
  names.pop_back();

  // One component, so the directory it goes in is the one the walk was given. Nothing is handed
  // back, because there is nothing to hand back that the caller does not already hold.
  if (names.empty()) {
    parent.status = SystemCallError::kSuccess;
    co_return parent;
  }

  std::vector<std::unique_ptr<base::rpc::Client>> walked;
  std::vector<std::unique_ptr<rpc::Directory::Client>> clients;
  std::vector<ChannelHandle> passed;

  auto *at = &from;
  unsigned follows = 0;

  for (size_t index = 0; index < names.size();) {
    std::string name = names[index];
    bool restart = false;

    auto request = at->openDirectoryRequest();
    request.setName(name.c_str());

    auto step = co_await request.send();
    if (!step.ok()) {
      parent.status = step.status();

      // Links are followed on the way to the parent for the reason openPath follows them: a walk
      // that stopped at one here and not there would make creating a file somewhere mean something
      // different from reading one there.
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
          }

          continue;
        }
      }

      break;
    }

    if (auto changed = step.results().getDevice()) {
      parent.device = changed;
    }

    // **Nothing is started on the last one.** It is what this answers with, and the caller builds
    // its own client over it -- so a client started here would be a second reader of a channel that
    // speaks to one, and the two would take each other's replies. Every directory before it is
    // opened only to reach the next, so those do get one.
    if (index + 1 == names.size()) {
      parent.status = SystemCallError::kSuccess;
      parent.directory = step.handles.directory;
      break;
    }

    auto transport = std::make_unique<base::rpc::Client>(executor, step.handles.directory,
                                                         rpc::Directory::kInterfaceId);
    transport->start();

    walked.push_back(std::move(transport));
    passed.push_back(step.handles.directory);
    clients.push_back(std::make_unique<rpc::Directory::Client>(*walked.back()));
    at = clients.back().get();
    ++index;
  }

  // Every directory the walk passed through is closed behind it, the way openPath closes them.
  for (auto &transport : walked) {
    transport->stop();
  }

  for (auto channel : passed) {
    base::handleClose(channel);
  }

  co_return parent;
}

base::Async<Parent> openParent(base::Executor &executor, rpc::Directory::Client &from,
                               std::string_view path, uint64_t device, bool followLast) {
  std::string current(path);

  for (unsigned follows = 0;; ++follows) {
    auto parent = co_await openParentOnce(executor, from, current, device);
    if (!followLast || !parent.ok()) {
      co_return parent;
    }

    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Directory::Client> owned;
    auto *at = &from;
    if (parent.directory.isValid()) {
      transport = std::make_unique<base::rpc::Client>(executor, parent.directory,
                                                      rpc::Directory::kInterfaceId);
      transport->start();
      owned = std::make_unique<rpc::Directory::Client>(*transport);
      at = owned.get();
    }

    auto request = at->readLinkRequest();
    request.setName(parent.name.c_str());
    auto linked = co_await request.send();
    if (!linked.ok()) {
      if (transport) {
        transport->stop();
      }
      co_return parent;
    }

    auto target = std::string(linked.results().getTarget().cStr());
    if (transport) {
      transport->stop();
      base::handleClose(parent.directory);
    }

    if ((follows + 1 == kMaximumFollows) || target.empty()) {
      parent.directory = {};
      parent.status = SystemCallError::kTooManyLinks;
      co_return parent;
    }

    if (target.front() == '/') {
      current = std::move(target);
      continue;
    }

    // A relative target is relative to the directory holding the link. Rebuilding a path from the
    // original root deliberately walks any intermediate links again; it reaches the same
    // capability and keeps this helper's answer independent of temporary clients used above.
    std::vector<std::string> names;
    if (!components(current, names) || names.empty()) {
      parent.directory = {};
      parent.status = SystemCallError::kInvalid;
      co_return parent;
    }
    names.pop_back();

    current.clear();
    for (const auto &name : names) {
      current += '/';
      current += name;
    }
    if (!current.empty()) {
      current += '/';
    }
    current += target;
  }
}
} // namespace desktop::vfs
