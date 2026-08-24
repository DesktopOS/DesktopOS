/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Namespace
 *   Desktop Core Program
 **********************************************************/
#include "naming.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/name.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// The namespace.
//
// One idea again: that there is a single tree, and that everything reachable has a place in it. The
// system's own files are at /Desktop and every readable volume is at /Volumes under whatever it
// calls itself. Nothing else is assembled here -- what is below a mount point belongs to whoever
// mounted it.
//
// This knows no storage format. It asks the file system service to mount things and holds the roots
// it gets back; the only directories it serves itself are the two that hold mount points, and they
// hold nothing else. When /Desktop becomes a real immutable system volume rather than the blob the
// machine booted from, what changes is the source named below and nothing here.
//
// **A caller reaches this by asking for a root and walking it.** There is no method here that takes
// an absolute path, and that absence is the design: a Directory handle is the capability, so a
// program reaches exactly what it was given a directory of. That is what makes a container a
// process handed a different root rather than a thing this service has to know about.
namespace desktop::vfs {
namespace {

// The two directories this serves itself, and what is mounted in each.
constexpr const char *kSystemMount = "Desktop";
constexpr const char *kVolumesMount = "Volumes";

// What the file system service calls the blob the machine booted from.
constexpr const char *kArchiveSource = "archive";

class Namespace;

// A directory of mount points, and nothing else.
//
// It holds no files -- open() can only ever fail -- because a mount point is where another file
// system begins and this layer has nothing of its own to put beside them. Opening one mounts its
// source again, which the file system service answers out of what it read the first time, so a
// second opening costs a message rather than a disk.
class Mounts : public rpc::Directory::Service {
public:
  struct Point {
    std::string name;
    std::string source;
  };

  Mounts(Namespace &owner, std::vector<Point> points) : owner_(owner), points_(std::move(points)) {}

  base::rpc::Handled open(OpenContext context) override {
    // Every name here is a directory. Saying so, rather than kNotFound, is the difference between
    // "there is no such thing" and "there is, and it is not a file".
    if (find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;

  base::rpc::Handled list(ListContext context) override {
    auto cursor = context.params().getCursor();
    if (cursor > points_.size()) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto count = static_cast<uint32_t>(points_.size()) - cursor;
    auto listed = context.results().initEntries(count);
    for (uint32_t index = 0; index < count; ++index) {
      listed[index].setName(points_[cursor + index].name.c_str());
      listed[index].setSize(0);
      listed[index].setDirectory(true);
    }

    context.results().setNext(cursor + count);
    context.results().setMore(false);
    context.reply();
    co_return;
  }

private:
  const Point *find(const char *name) const {
    for (const auto &point : points_) {
      if (base::sameName(point.name, name)) {
        return &point;
      }
    }

    return nullptr;
  }

  Namespace &owner_;
  std::vector<Point> points_;
};

class Namespace : public rpc::Vfs::Service {
public:
  Namespace(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  base::Executor &executor() { return executor_; }

  // Mounts a source again and answers with the fresh root. Sending a handle gives it away, so the
  // one this holds cannot be handed out; asking for another is what the file system service's own
  // caching is there for.
  base::Async<ChannelHandle> remount(const std::string &source) {
    if (!fileSystem_) {
      co_return ChannelHandle();
    }

    auto request = fileSystem_->mountRequest();
    request.setSource(source.c_str());

    auto mounted = co_await request.send();
    if (!mounted.ok()) {
      printf("Mounting %s again failed with %ld.\n", source.c_str(),
             static_cast<long>(mounted.status()));
      co_return ChannelHandle();
    }

    co_return mounted.handles.root;
  }

  // Builds the tree, before anyone can ask for it.
  base::Task assemble() {
    auto reached = co_await open("filesystem");
    if (!reached.isValid()) {
      executor_.stop();
      co_return;
    }

    fileSystemTransport_ =
        std::make_unique<base::rpc::Client>(executor_, reached, rpc::FileSystem::kInterfaceId);
    fileSystem_ = std::make_unique<rpc::FileSystem::Client>(*fileSystemTransport_);
    fileSystemTransport_->start();

    // The system's files first, because a machine with no disks at all should still have /Desktop.
    std::vector<Mounts::Point> roots;
    auto system = co_await mountable(kArchiveSource);
    if (system.first) {
      roots.push_back({kSystemMount, kArchiveSource});
    } else {
      printf("Nothing could be mounted at /%s.\n", kSystemMount);
    }

    // Then every volume that will mount, each under what it calls itself.
    std::vector<Mounts::Point> volumes;
    auto listed = co_await volumeNames();
    for (const auto &name : listed) {
      auto mounted = co_await mountable(name);
      if (!mounted.first) {
        printf("%s holds no file system this can read.\n", name.c_str());
        continue;
      }

      std::vector<std::string> taken;
      for (const auto &point : volumes) {
        taken.push_back(point.name);
      }

      auto point = mountPointName(mounted.second, taken);
      printf("/%s/%s is %s.\n", kVolumesMount, point.c_str(), name.c_str());
      volumes.push_back({std::move(point), name});
    }

    roots.push_back({kVolumesMount, std::string()});
    volumes_ = std::make_unique<Mounts>(*this, std::move(volumes));
    root_ = std::make_unique<Mounts>(*this, std::move(roots));

    executor_.stop();
  }

  // The one directory that is not a mount point: /Volumes, which this serves rather than mounts.
  Mounts *volumes() { return volumes_.get(); }

  ChannelHandle serve(Mounts &directory) {
    auto pair = base::Channel::create();

    auto server =
        std::make_unique<rpc::Directory::Server>(executor_, pair.second.handle(), directory);
    server->start();

    servers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

  base::rpc::Handled root(RootContext context) override {
    if (!root_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.root = serve(*root_);
    context.reply();
    co_return;
  }

private:
  // A ServiceRegistry open, awaited.
  base::Async<ChannelHandle> open(const char *name) {
    auto request = registry_.openRequest();
    request.setName(name);

    auto opened = co_await request.send();
    if (!opened.ok()) {
      printf("The namespace could not reach \"%s\": %ld.\n", name,
             static_cast<long>(opened.status()));
      co_return ChannelHandle();
    }

    co_return opened.handles.service;
  }

  // Every volume the partition layer found. An empty list is a machine with no readable disk, which
  // is not an error -- the namespace is then /Desktop and an empty /Volumes.
  base::Async<std::vector<std::string>> volumeNames() {
    std::vector<std::string> names;

    auto reached = co_await open("volumes");
    if (!reached.isValid()) {
      co_return names;
    }

    volumesTransport_ =
        std::make_unique<base::rpc::Client>(executor_, reached, rpc::VolumeRegistry::kInterfaceId);
    rpc::VolumeRegistry::Client volumes(*volumesTransport_);
    volumesTransport_->start();

    auto listed = co_await volumes.listRequest().send();
    if (!listed.ok()) {
      printf("Listing volumes failed with %ld.\n", static_cast<long>(listed.status()));
      co_return names;
    }

    for (auto name : listed.results().getVolumes()) {
      names.push_back(name.cStr());
    }

    co_return names;
  }

  // Mounts a source to find out whether it can be, and what it calls itself. The root that comes
  // back is closed: what is wanted here is the label and the answer, and a caller that opens the
  // mount point later gets a root of its own.
  base::Async<std::pair<bool, std::string>> mountable(const std::string &source) {
    auto request = fileSystem_->mountRequest();
    request.setSource(source.c_str());

    auto mounted = co_await request.send();
    if (!mounted.ok()) {
      co_return std::pair<bool, std::string>{false, std::string()};
    }

    base::handleClose(mounted.handles.root);
    co_return std::pair<bool, std::string>{true, mounted.results().getLabel().cStr()};
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> fileSystemTransport_;
  std::unique_ptr<rpc::FileSystem::Client> fileSystem_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<Mounts> root_;
  std::unique_ptr<Mounts> volumes_;
  std::vector<std::unique_ptr<rpc::Directory::Server>> servers_;
  std::vector<base::Channel> held_;
};

base::rpc::Handled Mounts::openDirectory(OpenDirectoryContext context) {
  const auto *point = find(context.params().getName().cStr());
  if (!point) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // The one mount point this layer serves itself rather than mounting: /Volumes holds mount points
  // and nothing else, so there is nothing to ask a file system for.
  if (point->source.empty()) {
    context.handles.directory = owner_.serve(*owner_.volumes());
    context.reply();
    co_return;
  }

  auto source = point->source;
  auto root = co_await owner_.remount(source);
  if (!root.isValid()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  context.handles.directory = root;
  context.reply();
  co_return;
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Namespace &tree)
      : executor_(executor), tree_(tree) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Vfs::Server>(executor_, context.paramHandles.client, tree_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Namespace &tree_;
  std::vector<std::unique_ptr<rpc::Vfs::Server>> callers_;
};
} // namespace
} // namespace desktop::vfs

int main(int, char *argv[], char *[]) {
  printf("%s is running.\n", argv[0]);

  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    printf("%s was not started as a service and has nothing to answer.\n", argv[0]);
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    printf("%s has no port to run on.\n", argv[0]);
    return 1;
  }

  desktop::vfs::Namespace tree(executor, bootstrap);

  try {
    // Assembling first and answering afterwards, on the one executor, as every service below this
    // one does. The Loader is inside the open() that started this process and is waiting for the
    // connect below, so nothing can ask for a root until there is a tree to hand out.
    desktop::vfs::ProviderImplementation answering(executor, tree);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    executor.spawn(tree.assemble());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    printf("%s could not assemble a namespace: %s.\n", argv[0], thrown.what());
    return 1;
  }

  printf("The namespace's loop ended, which it should not have.\n");
  return 1;
}
