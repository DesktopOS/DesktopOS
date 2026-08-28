/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   A mounted volume and everything served out of it
 *   Desktop File System Library
 **********************************************************/
#include <base/channel.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/name.h>
#include <base/rpc/server.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/entry.h>
#include <filesystem/volume.h>
#include <string.h>
#include <utility>

namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }
} // namespace

class DirectoryService;
class FileService;

// Everything one mounted volume holds, out of line so that the header costs its includers nothing.
struct Volume::State {
  base::Executor &executor;
  std::unique_ptr<Format> format;
  std::unique_ptr<Reader> reader;

  // The pager's port, bound to the executor's so that a request arrives as one more thing the loop
  // has to do rather than as a thread of its own.
  base::Port port;
  base::Pager pager;

  // One open file: what the format calls it, how long it is, and the pages that are its cache. Two
  // openings of one name are handed the same pageset, which is the whole of the caching model.
  //
  // Held by pointer and never moved, because the pager's key is the index and the fill path holds a
  // reference across a disk read.
  struct File {
    Inode inode = 0;
    uint64_t size = 0;
    base::Pageset pages;

    // What the directory entry this was opened from said. Held rather than re-read, because the
    // entry is what knows and a file has no record of its own to go back to.
    uint64_t modified = 0;
    bool readOnly = false;
  };

  std::vector<std::unique_ptr<File>> files;

  // Directories decoded once and held, keyed the same way. A directory is read where it is opened
  // rather than where it is first asked about, which is what lets every handler answer without
  // waiting.
  struct Directory {
    Inode inode = 0;
    std::vector<Entry> entries;

    // What the entry this was opened from said, as File carries it. Zero for the root, which has
    // no parent to hold an entry for it.
    uint64_t modified = 0;
    bool readOnly = false;
  };

  std::vector<std::unique_ptr<Directory>> directories;

  // Everything served, kept for as long as this process runs. See the note on Volume.
  std::vector<std::unique_ptr<DirectoryService>> directoryServices;
  std::vector<std::unique_ptr<FileService>> fileServices;
  std::vector<std::unique_ptr<rpc::Directory::Server>> directoryServers;
  std::vector<std::unique_ptr<rpc::File::Server>> fileServers;
  std::vector<base::Channel> held;

  // Both out of line, at the bottom of this file, because the services this holds are only complete
  // there -- and a constructor has to be able to unwind, which means destroying those vectors.
  State(base::Executor &running, std::unique_ptr<Format> reading, std::unique_ptr<Reader> volume);
  ~State();

  // The file at an inode, opening it if this is the first time anything asked. The index is the
  // pager's key for it.
  size_t openFile(const Entry &entry);

  // The entries of a directory, read if this is the first time anything asked.
  base::Async<Directory *> openDirectory(Inode inode, uint64_t modified = 0, bool readOnly = false);

  ChannelHandle serveDirectory(Directory &directory);
  ChannelHandle serveFile(size_t index);

  base::Task serve();
  base::Task fill(size_t index, uint64_t offset, uint64_t length);
};

// A directory, and the whole of what a caller holding one may reach.
class DirectoryService : public rpc::Directory::Service {
public:
  DirectoryService(Volume::State &volume, Volume::State::Directory &directory)
      : volume_(volume), directory_(directory) {}

  base::rpc::Handled open(OpenContext context) override {
    const auto *entry = findEntry(directory_.entries, context.params().getName().cStr(), false);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.file = volume_.serveFile(volume_.openFile(*entry));
    context.reply();
    co_return;
  }

  base::rpc::Handled info(InfoContext context) override {
    context.results().setModified(directory_.modified);
    context.results().setReadOnly(directory_.readOnly);
    context.results().setInode(directory_.inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    const auto *entry = findEntry(directory_.entries, context.params().getName().cStr(), true);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto *opened = co_await volume_.openDirectory(entry->inode, entry->modified, entry->readOnly);
    if (!opened) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    context.handles.directory = volume_.serveDirectory(*opened);
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (!listEntries(context.results(), directory_.entries, context.params().getCursor())) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  Volume::State &volume_;
  Volume::State::Directory &directory_;
};

// A file, which is its pages and their length.
class FileService : public rpc::File::Service {
public:
  FileService(Volume::State &volume, size_t index) : volume_(volume), index_(index) {}

  base::rpc::Handled info(InfoContext context) override {
    auto &file = *volume_.files[index_];

    context.results().setSize(file.size);
    context.results().setModified(file.modified);
    context.results().setReadOnly(file.readOnly);
    context.results().setInode(file.inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override {
    auto &file = *volume_.files[index_];

    // The handle moves when it is sent, and this pageset is the cache: what goes out is a duplicate
    // that may be read and mapped and nothing else. Every opener of this file is handed one of
    // these, which is what makes them share the pages rather than each getting a copy.
    auto shared = file.pages.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                       PagesetRights::kRead | PagesetRights::kExecute);

    context.handles.pages = shared.handle();
    shared.release();

    context.results().setOffset(0);
    context.results().setSize(file.size);
    context.results().setModified(file.modified);
    context.results().setReadOnly(file.readOnly);
    context.results().setInode(file.inode);
    context.results().setInode(file.inode);
    context.reply();
    co_return;
  }

private:
  Volume::State &volume_;
  size_t index_;
};

// The entry rather than its parts, now that what a file knows about itself is more than a length
// and all of it comes from the same place.
size_t Volume::State::openFile(const Entry &entry) {
  for (size_t index = 0; index < files.size(); ++index) {
    if (files[index]->inode == entry.inode) {
      return index;
    }
  }

  auto size = entry.size;
  auto file = std::make_unique<File>();
  file->inode = entry.inode;
  file->size = size;
  file->modified = entry.modified;
  file->readOnly = entry.readOnly;

  // At least one page, so that a file of no length is still something a caller can map and be given
  // nothing rather than having to find out there is no pageset. The bytes past `size` in the last
  // page read as zero, which is what fill() below is careful about.
  auto extent = size ? roundUp(size, kPageSize) : kPageSize;

  // The key is the index, which is what a request packet carries back and what makes finding the
  // file it is about an array lookup rather than a search.
  file->pages = pager.createPageset(files.size(), extent);
  files.push_back(std::move(file));
  return files.size() - 1;
}

// The metadata defaults because the root is opened without an entry to take it from -- see the
// note on Directory.info in services/filesystem/filesystem.capnp.
base::Async<Volume::State::Directory *> Volume::State::openDirectory(Inode inode, uint64_t modified,
                                                                     bool readOnly) {
  for (auto &directory : directories) {
    if (directory->inode == inode) {
      co_return directory.get();
    }
  }

  auto directory = std::make_unique<Directory>();
  directory->inode = inode;
  directory->modified = modified;
  directory->readOnly = readOnly;
  if (!co_await format->list(*reader, inode, directory->entries)) {
    co_return nullptr;
  }

  directories.push_back(std::move(directory));
  co_return directories.back().get();
}

ChannelHandle Volume::State::serveDirectory(Directory &directory) {
  auto service = std::make_unique<DirectoryService>(*this, directory);
  auto pair = base::Channel::create();

  auto server = std::make_unique<rpc::Directory::Server>(executor, pair.second.handle(), *service);
  server->start();

  directoryServices.push_back(std::move(service));
  directoryServers.push_back(std::move(server));
  held.push_back(std::move(pair.second));
  return pair.first.release();
}

ChannelHandle Volume::State::serveFile(size_t index) {
  auto service = std::make_unique<FileService>(*this, index);
  auto pair = base::Channel::create();

  auto server = std::make_unique<rpc::File::Server>(executor, pair.second.handle(), *service);
  server->start();

  fileServices.push_back(std::move(service));
  fileServers.push_back(std::move(server));
  held.push_back(std::move(pair.second));
  return pair.first.release();
}

base::Task Volume::State::serve() {
  for (;;) {
    PortPacket packets[8];
    size_t count = sizeof(packets) / sizeof(packets[0]);

    auto status = base::portWait(port.handle(), packets, &count, 0);
    if (status == SystemCallError::kNotReady) {
      // A port is a counting source, so this binding repeats and the wait can be made again.
      co_await base::Awaitable(executor, port.handle());
      continue;
    }

    if (status != SystemCallError::kSuccess) {
      co_return;
    }

    for (size_t index = 0; index < count; ++index) {
      const auto &packet = packets[index];
      if ((packet.type != PortPacket::Type::kPager) ||
          (packet.pager.command != PagerCommand::kRead)) {
        continue;
      }

      // Spawned rather than awaited here, so that a request whose disk read is in flight does not
      // stop the next one from starting. The pages a request claimed are its own, so two of these
      // never fill the same page.
      executor.spawn(
          fill(static_cast<size_t>(packet.key), packet.pager.offset, packet.pager.length));
    }
  }
}

base::Task Volume::State::fill(size_t index, uint64_t offset, uint64_t length) {
  auto &file = *files[index];
  auto blockSize = reader->blockSize();

  // A buffer of this volume's, filled here and then handed to the kernel as the pages of the file.
  // Its own pool rather than the one the format reads through, because filling a page asks the
  // format where the bytes are and that read must not be waiting for a buffer this one is holding.
  auto scratch = co_await reader->claim();
  auto ok = static_cast<bool>(scratch);

  if (ok) {
    // Everything the reads below do not cover: a hole, a short file, the slack at the end of the
    // last cluster. What map() promises is that the bytes past the file's length read as zero, and
    // a volume does not clear that slack, so this is where the promise is kept.
    memset(scratch.data(), 0, length);

    for (uint64_t done = 0; done < length;) {
      auto at = offset + done;
      if (at >= file.size) {
        break;
      }

      auto where = co_await format->extent(*reader, file.inode, at);
      if (!where.length) {
        break;
      }

      auto want = length - done;
      if (where.length < want) {
        want = where.length;
      }

      // Whole blocks, because that is what the device moves, and the run began on a page boundary
      // so it began on a block boundary too.
      auto blocks = static_cast<uint32_t>(want / blockSize);
      if (!blocks) {
        ok = false;
        break;
      }

      if (!co_await reader->readInto(where.block, blocks, scratch.pages(), done)) {
        ok = false;
        break;
      }

      done += uint64_t{blocks} * blockSize;
    }
  }

  // The tail again, because the last block read carries whatever the volume holds after the file's
  // last byte.
  if (ok && (file.size > offset)) {
    auto tail = file.size - offset;
    if (tail < length) {
      memset(scratch.data() + tail, 0, length - tail);
    }
  }

  if (ok) {
    ok = base::pagerSupplyPages(pager.handle(), file.pages.handle(), offset,
                                scratch.pages().handle(), 0, length) == SystemCallError::kSuccess;
  }

  if (!ok) {
    // Permanent, and every faulter waiting on the run is told. A page that could not be read is not
    // a page that will read next time: what failed is the volume, and saying so is better than
    // leaving a program blocked on a request nothing is going to answer.
    desktop::base::logError("Reading %llu bytes at %llu of a file failed.",
                            static_cast<unsigned long long>(length),
                            static_cast<unsigned long long>(offset));
    base::pagerFailPages(pager.handle(), file.pages.handle(), offset, length,
                         static_cast<long>(SystemCallError::kUnexpected));
  }

  co_return;
}

Volume::State::State(base::Executor &running, std::unique_ptr<Format> reading,
                     std::unique_ptr<Reader> volume)
    : executor(running), format(std::move(reading)), reader(std::move(volume)),
      port(base::PortRef::create()), pager(base::PagerRef::create(port)) {}

Volume::State::~State() = default;

Volume::Volume(base::Executor &executor, std::unique_ptr<Format> format,
               std::unique_ptr<Reader> reader)
    : state_(std::make_unique<State>(executor, std::move(format), std::move(reader))) {}

Volume::~Volume() = default;

const std::string &Volume::label() const { return state_->format->label(); }

const std::string &Volume::identifier() const { return state_->format->identifier(); }

base::Async<bool> Volume::mount() {
  if (!co_await state_->reader->describe()) {
    co_return false;
  }

  if (!co_await state_->format->probe(*state_->reader)) {
    co_return false;
  }

  if (!co_await state_->openDirectory(state_->format->root())) {
    co_return false;
  }

  // Only once the volume is readable, so that a pager exists exactly when there is something for it
  // to answer about.
  state_->executor.spawn(state_->serve());
  co_return true;
}

ChannelHandle Volume::serveRoot() {
  for (auto &directory : state_->directories) {
    if (directory->inode == state_->format->root()) {
      return state_->serveDirectory(*directory);
    }
  }

  return ChannelHandle();
}
} // namespace desktop::filesystem
