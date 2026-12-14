/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <filesystem/lockservice.h>
#include <filesystem/served.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// The file system that is already in memory.
//
// It neither reads nor pages: the kernel provides the archive as a pageset before this program
// starts, so a file is a window onto that pageset rather than a separate cache. This is the
// simplest case of File.map's design, and why library/filesystem is not used here.
//
// A separate service rather than part of the FAT service, since the file systems a program reads
// are declared in its manifest and probed. This one accepts only the source "archive", which is its
// whole probe.
namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// The source name the archive is mounted by. A name rather than a flag, since mounts are requested
// by name and "archive" is what it is called throughout the system.
constexpr const char *kArchiveSource = "archive";

// The archive holds the system's own files, and the namespace mounts them at /Desktop by rule
// rather than by label, so this is only for display.
constexpr const char *kArchiveLabel = "Desktop";

// The archive directory holding the system's files. Its paths are absolute system paths, so
// mounting its /Desktop at the namespace's /Desktop makes them match rather than nesting one inside
// the other.
constexpr std::string_view kArchiveRoot = "/Desktop";

// A read-only pageset mapping held for the service's lifetime: the kernel provides the archive as a
// pageset, and it is read in place rather than copied.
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

// The archive's Directory implementation.
//
// Nothing waits or pages. The bytes are in a pageset before this program starts, so a file is a
// window onto it rather than a separate cache.
class ArchiveVolume;

class ArchiveDirectory : public rpc::Directory::Service {
public:
  ArchiveDirectory(ArchiveVolume &volume, size_t node) : volume_(volume), node_(node) {}

  base::rpc::Handled open(OpenContext context) override;
  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;
  base::rpc::Handled list(ListContext context) override;

  // Everything here is read-only already, so a restricted channel is another of the same.
  base::rpc::Handled restrict(RestrictContext context) override;

  // Answered rather than left to the default: the archive records no times or attributes, and
  // "unknown" differs from "no such directory", which the unimplemented default would say.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setInode(archive::inodeOf(node_, true));
    context.results().setReadOnly(true);
    context.results().setMode(archive::kArchiveMode);
    context.reply();
    co_return;
  }

  // The archive is fixed when it is built, as its links are. Read-only, the answer that says so,
  // rather than the unimplemented default's kNotFound.
  base::rpc::Handled createLink(CreateLinkContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // As createLink: the archive keeps no modes to change.
  base::rpc::Handled setMode(SetModeContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // The archive is fixed at boot, so there is never a change to wait for.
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
    // No modification time: the archive records only a path, offset and length, and zero means
    // unknown. It has an inode, since the tree built from it numbers what it found, and it is
    // always read-only.
    context.results().setSize(file_.size);
    context.results().setAllocated(file_.size);
    context.results().setReadOnly(true);
    context.results().setInode(file_.inode);
    context.results().setMode(archive::kArchiveMode);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override;

  // Every descriptor on the archive is read-only, so only shared locks are taken, but a test for an
  // exclusive one still finds them.
  base::rpc::Handled openLocks(OpenLocksContext context) override;
  base::rpc::Handled clone(CloneContext context) override;

  // The archive keeps no version (File.version), so zero.
  base::rpc::Handled version(VersionContext context) override {
    context.results().setVersion(0);
    context.reply();
    co_return;
  }

private:
  ArchiveVolume &volume_;
  archive::File file_;
};

// One mounted archive and everything served from it. Nothing here is destroyed, for the reason
// given by library/filesystem's Volume.
class ArchiveVolume {
public:
  ArchiveVolume(base::Executor &executor, Mapping mapping, std::string_view root)
      : executor_(executor), mapping_(std::move(mapping)), reader_(mapping_.base, mapping_.size) {
    built_ = tree_.build(reader_, root);
  }

  // The archive's size, the only space information there is.
  uint64_t extent() const { return mapping_.size; }

  bool built() const { return built_; }
  const archive::Tree &tree() const { return tree_; }
  const Mapping &mapping() const { return mapping_; }

  ChannelHandle serveDirectory(size_t node) {
    auto directory = std::make_unique<ArchiveDirectory>(*this, node);
    auto pair = base::Channel::create();

    auto server =
        std::make_unique<rpc::Directory::Server>(executor_, std::move(pair.second), *directory);
    server->start();

    directories_.push_back(std::move(directory));
    directoryServers_.push_back(std::move(server));

    return pair.first.release();
  }

  ChannelHandle serveFile(archive::File file) {
    auto served = std::make_unique<ArchiveFile>(*this, file);
    auto pair = base::Channel::create();

    auto server = std::make_unique<rpc::File::Server>(executor_, std::move(pair.second), *served);
    server->start();

    files_.push_back(std::move(served));
    fileServers_.push_back(std::move(server));

    return pair.first.release();
  }

  // A new FileLocks channel on the locks of the file at `inode`, made the first time one is asked
  // for.
  ChannelHandle serveLocks(uint64_t inode, uint64_t process) {
    auto &state = locks_[inode];
    if (!state) {
      state = std::make_shared<LockState>();
    }
    return lockChannels_.serve(executor_, state, process);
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
  std::unordered_map<uint64_t, std::shared_ptr<LockState>> locks_;
  LockChannels lockChannels_;
};

base::rpc::Handled ArchiveFile::map(MapContext context) {
  const auto &mapping = volume_.mapping();
  auto at = static_cast<const uint8_t *>(file_.data) - static_cast<const uint8_t *>(mapping.base);

  // tools/mkbootarchive.py starts every payload on a page boundary, so a caller can map an archive
  // file directly rather than copying it. A build that stopped doing so would fail here rather than
  // produce a bad offset.
  if (at % kPageSize) {
    context.fail(SystemCallError::kBadFormat);
    co_return;
  }

  // Read and execute only: every caller shares the pageset the kernel loaded at boot, and a
  // writable mapping would change it for every other reader.
  auto shared = mapping.pageset.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                          PagesetRights::kRead | PagesetRights::kExecute);

  context.handles.pages = std::move(shared);

  context.results().setOffset(static_cast<uint64_t>(at));
  context.results().setSize(file_.size);
  context.results().setAllocated(file_.size);
  context.results().setReadOnly(true);
  context.results().setInode(file_.inode);
  context.results().setMode(archive::kArchiveMode);
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveFile::openLocks(OpenLocksContext context) {
  context.handles.locks =
      base::Channel(volume_.serveLocks(file_.inode, context.params().getProcess()));
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveFile::clone(CloneContext context) {
  context.handles.file = base::Channel(volume_.serveFile(file_));
  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::list(ListContext context) {
  // Always read-only: the archive is memory the kernel placed before anything ran, and its handle
  // has no write right.
  if (!listEntries(context.results(), volume_.tree().node(node_).entries,
                   context.params().getCursor(), true)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  context.reply();
  co_return;
}

base::rpc::Handled ArchiveDirectory::restrict(RestrictContext context) {
  context.handles.directory = base::Channel(volume_.serveDirectory(node_));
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

  context.handles.file = base::Channel(volume_.serveFile(volume_.tree().file(entry->index)));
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

  context.handles.directory = base::Channel(volume_.serveDirectory(entry->index));
  context.reply();
  co_return;
}

class Mounter : public rpc::FileSystem::Service {
public:
  explicit Mounter(base::Executor &executor) : executor_(executor) {}

  // Maps the archive and builds the tree its paths imply, once; later mounts serve another
  // Directory from the same tree.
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
      desktop::base::logError("Mounting the boot archive failed: %s.", thrown.what());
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

    context.handles.root = base::Channel(archive_->serveDirectory(archive::Tree::kRoot));
    context.results().setLabel(kArchiveLabel);
    context.results().setIdentifier("archive");
    context.results().setFormat("archive");

    // Always read-only regardless of the request. The archive's handle has no write right, so this
    // is a fact rather than a policy.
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

    // Nothing to flush. The archive is a read-only pageset the boot loader left in memory, so there
    // is no device below it and nothing dirty above it.
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    std::string wanted = context.params().getSource().cStr();
    if ((wanted != kArchiveSource) || !mountArchive()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Every byte is in use and none can be freed, as for any read-only image in memory. Answered
    // rather than refused, since "none free" is accurate and kNoCall would mean the format cannot
    // report space.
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

} // namespace
} // namespace desktop::filesystem

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::filesystem::Mounter mounter(executor);

  try {
    desktop::filesystem::FileSystemProvider answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not start: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
