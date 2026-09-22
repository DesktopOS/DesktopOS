/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The boot archive as a file system
 *   Desktop Core Program
 **********************************************************/
#include "archive.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/entry.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The one file system that is already in memory.
//
// It reads nothing and pages nothing: the kernel hands the archive over as a pageset before this
// program starts, so a file of it is a window onto that one pageset rather than a cache of its own.
// That is the degenerate case File.map exists in the shape it does for, and it is why none of
// library/filesystem is here.
//
// A service of its own rather than a branch of the FAT one, because what a program can read is
// declared in its manifest and matched by asking it. This one answers to a source called "archive"
// and to nothing else, which is the whole of its probe.
namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// The name the archive is asked for by. It is a name rather than a flag because a mount is asked
// for by name, and "archive" is what the thing is called everywhere else in the system.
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

  // Answered rather than left to fail: the archive format records no times and no attributes, and
  // "it does not know" is a different thing from "there is no such directory", which is what the
  // unimplemented default would say.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setInode(archive::inodeOf(node_, true));
    context.results().setReadOnly(true);
    context.reply();
    co_return;
  }

  // The archive is fixed when the machine starts, so there is never a change to wait for.
  base::rpc::Handled watch(WatchContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  ArchiveVolume &volume_;
  size_t node_;
};

class ArchiveFile : public rpc::File::Service {
public:
  ArchiveFile(ArchiveVolume &volume, archive::File file) : volume_(volume), file_(file) {}

  base::rpc::Handled info(InfoContext context) override {
    // No modified time: the archive format records a path, an offset and a length and nothing else,
    // and zero is what "unknown" is. An inode it does have, because the tree it builds numbers what
    // it found -- and read-only it certainly is.
    context.results().setSize(file_.size);
    context.results().setReadOnly(true);
    context.results().setInode(file_.inode);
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

  // How large the archive is, which is the whole of what there is to say about its space.
  uint64_t extent() const { return mapping_.size; }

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
  context.results().setReadOnly(true);
  context.results().setInode(file_.inode);
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::list(ListContext context) {
  // Read-only, always: the archive is memory the kernel placed before anything ran, and the handle
  // to it carries no write right at all.
  if (!listEntries(context.results(), volume_.tree().node(node_).entries,
                   context.params().getCursor(), true)) {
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
  explicit Mounter(base::Executor &executor) : executor_(executor) {}

  // Maps the archive and builds the tree its paths imply. Once: every later mount of it serves
  // another Directory out of the same tree.
  bool mountArchive() {
    if (archive_) {
      return true;
    }

    try {
      auto mapping = mapRead(base::PagesetRef::bootArchive());
      auto volume = std::make_unique<ArchiveVolume>(executor_, std::move(mapping), kArchiveRoot);
      if (!volume->built()) {
        desktop::base::logWarning("The boot archive holds nothing under %.*s.",
                                  static_cast<int>(kArchiveRoot.size()), kArchiveRoot.data());
        return false;
      }

      archive_ = std::move(volume);
    } catch (const std::exception &thrown) {
      desktop::base::logError("The boot archive could not be mounted: %s.", thrown.what());
      return false;
    }

    return true;
  }

  base::rpc::Handled probe(ProbeContext context) override {
    std::string wanted = context.params().getSource().cStr();
    auto recognised = (wanted == kArchiveSource) && mountArchive();

    context.results().setRecognised(recognised);
    context.results().setLabel(recognised ? kArchiveLabel : "");
    context.results().setIdentifier(recognised ? "archive" : "");
    context.results().setFormat(recognised ? "archive" : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    std::string wanted = context.params().getSource().cStr();
    if ((wanted != kArchiveSource) || !mountArchive()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.root = archive_->serveDirectory(archive::Tree::kRoot);
    context.results().setLabel(kArchiveLabel);
    context.results().setIdentifier("archive");
    context.results().setFormat("archive");

    // Always, whatever was asked for. The archive is one pageset over memory the kernel placed
    // before anything ran, and the handle to it carries no write right at all -- so this is what is
    // true rather than a policy this service has.
    context.results().setReadOnly(true);
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    std::string wanted = context.params().getSource().cStr();
    if ((wanted != kArchiveSource) || !mountArchive()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Nothing to put anywhere. The archive is a read-only pageset the boot loader left in memory,
    // so there is no device under it and never anything dirty above it.
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    std::string wanted = context.params().getSource().cStr();
    if ((wanted != kArchiveSource) || !mountArchive()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Every byte of it is in use and none of it can ever be given back, which is what a read-only
    // image already in memory is. Answering rather than refusing, because "none free" is the true
    // answer here and kNoCall would mean this format cannot say.
    context.results().setBlockSize(1);
    context.results().setTotalBlocks(archive_->extent());
    context.results().setFreeBlocks(0);
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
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
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::filesystem::Mounter mounter(executor);

  try {
    desktop::filesystem::ProviderImplementation answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, provider, answering);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not start: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("The archive file system's loop ended, which it should not have.");
  return 1;
}
