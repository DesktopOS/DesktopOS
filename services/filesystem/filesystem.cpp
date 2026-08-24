/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   File system
 *   Desktop Core Program
 **********************************************************/
#include "archive.h"
#include "fatformat.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/entry.h>
#include <filesystem/volume.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>

// A file system, read only, over anything that speaks the Block class.
//
// It knows nothing about disks or partitions. It opens "volumes", asks the partition layer for one
// by name, and everything after that is block numbers within it -- which is what the partition
// layer exists to make true, and why a volume speaks Block rather than something of its own.
//
// Almost nothing else is here. Reading a volume, caching its files' pages and answering the page
// faults on them is library/filesystem, which every format shares; fatformat.cpp is the one format
// this program carries and is only the questions the library asks. What is left below is the
// archive, which is a file system already in memory and needs none of that, and the mounting that
// chooses between the two.
namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// The one source that is not a volume. It is a name rather than a flag because a mount is asked for
// by name, and "archive" is what the thing is called everywhere else in the system.
constexpr const char *kArchiveSource = "archive";

// What the archive holds is the system's own files, and the namespace puts them at /Desktop by rule
// rather than by label -- so this is for anything that prints what it mounted, and nothing else.
constexpr const char *kArchiveLabel = "Desktop";

// Where in the archive the system's files are. Its paths were written as absolute system paths, so
// mounting its /Desktop at the namespace's /Desktop makes the two agree exactly rather than nesting
// one inside the other. A real system volume would have these files at its own root, and this line
// is what disappears when the ramdisk is replaced by one.
constexpr std::string_view kArchiveRoot = "/Desktop";

// A pageset mapped read only for as long as this holds it, which is how the archive is reached: the
// kernel hands it over as a pageset and it is read in place rather than copied out.
struct Mapping {
  base::Pageset pageset;
  base::Vmar vmar;
  const void *base = nullptr;
  size_t size = 0;
};

Mapping mapRead(base::Pageset pageset) {
  Mapping mapping;
  auto extent = pageset.size();

  mapping.vmar = base::Vmar::reserve(kCurrentAddressSpace, extent);
  mapping.base = reinterpret_cast<const void *>(mapping.vmar.map(
      pageset, extent, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.vmar.start()));
  mapping.size = extent;
  mapping.pageset = std::move(pageset);
  return mapping;
}

// The archive's side, which is the whole of a file system that is already in memory.
//
// Nothing here waits and nothing here pages. The bytes are in a pageset before this program starts,
// so a file of the archive is a window onto that one pageset rather than a cache of its own --
// which is the degenerate case File.map exists in the shape it does for.
class ArchiveVolume;

class ArchiveDirectory : public rpc::Directory::Service {
public:
  ArchiveDirectory(ArchiveVolume &volume, size_t node) : volume_(volume), node_(node) {}

  base::rpc::Handled open(OpenContext context) override;
  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;
  base::rpc::Handled list(ListContext context) override;

private:
  ArchiveVolume &volume_;
  size_t node_;
};

class ArchiveFile : public rpc::File::Service {
public:
  ArchiveFile(ArchiveVolume &volume, archive::File file) : volume_(volume), file_(file) {}

  base::rpc::Handled info(InfoContext context) override {
    context.results().setSize(file_.size);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override;

private:
  ArchiveVolume &volume_;
  archive::File file_;
};

// One mounted archive and everything served out of it. Nothing here is ever destroyed, for the
// reason library/filesystem's Volume gives.
class ArchiveVolume {
public:
  ArchiveVolume(base::Executor &executor, Mapping mapping, std::string_view root)
      : executor_(executor), mapping_(std::move(mapping)), reader_(mapping_.base, mapping_.size) {
    built_ = tree_.build(reader_, root);
  }

  bool built() const { return built_; }
  const archive::Tree &tree() const { return tree_; }
  const Mapping &mapping() const { return mapping_; }

  ChannelHandle serveDirectory(size_t node) {
    auto directory = std::make_unique<ArchiveDirectory>(*this, node);
    auto pair = base::Channel::create();

    auto server =
        std::make_unique<rpc::Directory::Server>(executor_, pair.second.handle(), *directory);
    server->start();

    directories_.push_back(std::move(directory));
    directoryServers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

  ChannelHandle serveFile(archive::File file) {
    auto served = std::make_unique<ArchiveFile>(*this, file);
    auto pair = base::Channel::create();

    auto server = std::make_unique<rpc::File::Server>(executor_, pair.second.handle(), *served);
    server->start();

    files_.push_back(std::move(served));
    fileServers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

private:
  base::Executor &executor_;
  Mapping mapping_;
  BootArchive reader_;
  archive::Tree tree_;
  bool built_ = false;
  std::vector<std::unique_ptr<ArchiveDirectory>> directories_;
  std::vector<std::unique_ptr<ArchiveFile>> files_;
  std::vector<std::unique_ptr<rpc::Directory::Server>> directoryServers_;
  std::vector<std::unique_ptr<rpc::File::Server>> fileServers_;
  std::vector<base::Channel> held_;
};

base::rpc::Handled ArchiveFile::map(MapContext context) {
  const auto &mapping = volume_.mapping();
  auto at = static_cast<const uint8_t *>(file_.data) - static_cast<const uint8_t *>(mapping.base);

  // tools/mkbootarchive.py starts every payload on a page boundary, which is what makes a file of
  // the archive something a caller can map directly rather than a window it would have to copy out
  // of. A build that stopped doing that would break this rather than quietly hand out a bad offset.
  if (at % kPageSize) {
    context.fail(SystemCallError::kBadFormat);
    co_return;
  }

  // Read and execute and nothing else: every caller gets a handle to the one pageset the kernel
  // read at boot, and a writable mapping of it would change what every other reader sees.
  auto shared = mapping.pageset.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                          PagesetRights::kRead | PagesetRights::kExecute);

  context.handles.pages = shared.handle();
  shared.release();

  context.results().setOffset(static_cast<uint64_t>(at));
  context.results().setSize(file_.size);
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::list(ListContext context) {
  if (!listEntries(context.results(), volume_.tree().node(node_).entries,
                   context.params().getCursor())) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::open(OpenContext context) {
  const auto *entry =
      findEntry(volume_.tree().node(node_).entries, context.params().getName().cStr(), false);
  if (!entry) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  context.handles.file = volume_.serveFile(volume_.tree().file(entry->index));
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::openDirectory(OpenDirectoryContext context) {
  const auto *entry =
      findEntry(volume_.tree().node(node_).entries, context.params().getName().cStr(), true);
  if (!entry) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  context.handles.directory = volume_.serveDirectory(entry->index);
  context.reply();
  co_return;
}

class Mounter : public rpc::FileSystem::Service {
public:
  Mounter(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  // Opens the partition layer once, before any caller can ask for a mount.
  base::Task reach() {
    auto request = registry_.openRequest();
    request.setName("volumes");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      printf("The file system could not reach the partition layer: %ld.\n",
             static_cast<long>(opened.status()));
    } else {
      volumesTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service,
                                                              rpc::VolumeRegistry::kInterfaceId);
      volumes_ = std::make_unique<rpc::VolumeRegistry::Client>(*volumesTransport_);
      volumesTransport_->start();
    }

    executor_.stop();
  }

  // Maps the archive and builds the tree its paths imply. Once: every later mount of it serves
  // another Directory out of the same tree.
  bool mountArchive() {
    try {
      auto mapping = mapRead(base::PagesetRef::bootArchive());
      auto volume = std::make_unique<ArchiveVolume>(executor_, std::move(mapping), kArchiveRoot);
      if (!volume->built()) {
        printf("The boot archive holds nothing under %.*s.\n",
               static_cast<int>(kArchiveRoot.size()), kArchiveRoot.data());
        return false;
      }

      archive_ = std::move(volume);
    } catch (const std::exception &thrown) {
      printf("The boot archive could not be mounted: %s.\n", thrown.what());
      return false;
    }

    return true;
  }

  base::rpc::Handled mount(MountContext context) override {
    std::string wanted = context.params().getSource().cStr();

    // Mounted already, so the same root rather than a second reading of it. This is what lets the
    // namespace answer a second opening of a mount point by mounting again, rather than by giving
    // away the one handle it holds -- and it is also what makes two openings of one file share a
    // pageset, since the cache is the volume's.
    for (auto &mounted : mounted_) {
      if (mounted.name == wanted) {
        context.handles.root = mounted.volume->serveRoot();
        context.results().setLabel(mounted.volume->label().c_str());
        context.reply();
        co_return;
      }
    }

    if (wanted == kArchiveSource) {
      if (!archive_ && !mountArchive()) {
        context.fail(SystemCallError::kBadFormat);
        co_return;
      }

      context.handles.root = archive_->serveDirectory(archive::Tree::kRoot);
      context.results().setLabel(kArchiveLabel);
      context.reply();
      co_return;
    }

    if (!volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = volumes_->openRequest();
    request.setName(wanted.c_str());

    auto opened = co_await request.send();
    if (!opened.ok()) {
      printf("Opening the volume %s failed with %ld.\n", wanted.c_str(),
             static_cast<long>(opened.status()));
      context.fail(opened.status());
      co_return;
    }

    std::unique_ptr<Volume> volume;
    try {
      volume = std::make_unique<Volume>(executor_, std::make_unique<FatFormat>(),
                                        std::make_unique<Reader>(executor_, opened.handles.volume));
    } catch (const std::exception &thrown) {
      printf("Mounting %s failed: %s.\n", wanted.c_str(), thrown.what());
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    auto mounted = co_await volume->mount();
    if (!mounted) {
      printf("%s is not a volume this can read.\n", wanted.c_str());

      // Held rather than destroyed: a started rpc::Client is read by a detached coroutine, and a
      // volume that would not mount is rare enough that keeping it costs nothing worth reclaiming.
      retired_.push_back(std::move(volume));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    printf("%s calls itself \"%s\".\n", wanted.c_str(), volume->label().c_str());

    context.results().setLabel(volume->label().c_str());
    context.handles.root = volume->serveRoot();
    mounted_.push_back({wanted, std::move(volume)});
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumes_;

  struct Mounted {
    std::string name;
    std::unique_ptr<Volume> volume;
  };

  std::vector<Mounted> mounted_;
  std::vector<std::unique_ptr<Volume>> retired_;
  std::unique_ptr<ArchiveVolume> archive_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Mounter &mounter)
      : executor_(executor), mounter_(mounter) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server =
        std::make_unique<rpc::FileSystem::Server>(executor_, context.paramHandles.client, mounter_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Mounter &mounter_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> callers_;
};
} // namespace
} // namespace desktop::filesystem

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

  desktop::filesystem::Mounter mounter(executor, bootstrap);

  try {
    // Reaching the partition layer first and answering afterwards, on the one executor, as the
    // Device Manager and the partition layer both do. The Loader is inside the open() that started
    // this process and is waiting for the connect below, so nothing can ask for a mount until this
    // has somewhere to mount from.
    desktop::filesystem::ProviderImplementation answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    executor.spawn(mounter.reach());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    printf("%s could not start: %s.\n", argv[0], thrown.what());
    return 1;
  }

  printf("The file system's loop ended, which it should not have.\n");
  return 1;
}
