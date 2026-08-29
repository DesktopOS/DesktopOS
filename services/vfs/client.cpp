/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Path walking
 *   Desktop Core Program
 **********************************************************/
#include "client.h"

#include <base/handle.h>
#include <base/rpc/client.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::vfs {
namespace {

// Splits a path into the components a walk visits, or answers false for one this will not walk.
bool components(std::string_view path, std::vector<std::string_view> &into) {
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

    into.push_back(name);
  }

  return true;
}
} // namespace

base::Async<Opened> openPath(base::Executor &executor, rpc::Directory::Client &from,
                             std::string_view path, uint64_t device) {
  Opened opened;
  opened.device = device;

  std::vector<std::string_view> names;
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

  for (size_t index = 0; index < names.size(); ++index) {
    std::string name(names[index]);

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
      opened.status = directory.status();
      if (directory.ok()) {
        opened.directory = directory.handles.directory;
        if (auto changed = directory.results().getDevice()) {
          opened.device = changed;
        }
      }

      break;
    }

    auto request = at->openDirectoryRequest();
    request.setName(name.c_str());

    auto step = co_await request.send();
    if (!step.ok()) {
      opened.status = step.status();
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
base::Async<Parent> openParent(base::Executor &executor, rpc::Directory::Client &from,
                               std::string_view path, uint64_t device) {
  Parent parent;
  parent.device = device;

  std::vector<std::string_view> names;
  if (!components(path, names) || names.empty()) {
    parent.status = SystemCallError::kInvalid;
    co_return parent;
  }

  parent.name = std::string(names.back());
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

  for (size_t index = 0; index < names.size(); ++index) {
    std::string name(names[index]);

    auto request = at->openDirectoryRequest();
    request.setName(name.c_str());

    auto step = co_await request.send();
    if (!step.ok()) {
      parent.status = step.status();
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
} // namespace desktop::vfs
