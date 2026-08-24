/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   File system
 *   Desktop Core Program
 **********************************************************/
#include "archive.h"
#include "entry.h"
#include "fat.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/name.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <deque>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string.h>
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
// The format is in fat.cpp and does no reading; this does the reading and no decoding. That split
// is what keeps the awaits in one file and the byte layout in the other.
namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// What one read of a volume moves. The driver underneath bounces every transfer through a slot of
// its own, so a request larger than one of those comes back short rather than failing -- which is
// why every loop below is written around `transferred` rather than around asking for the whole
// thing. This is that slot's size, so the common read is one transfer rather than four.
constexpr size_t kStagingSize = 8 * kPageSize;

// How many reads of one volume can be in flight. Several rather than one, because the driver
// underneath runs several transfers at once and a volume with a single buffer could use none of
// that. Four rather than more because a buffer is a pageset, a reservation and a mapping held for
// as long as the volume is mounted, and nothing yet asks for more of them at once.
constexpr size_t kStagingBuffers = 4;

// A chain longer than this is a volume whose file allocation table loops, which is the one way a
// corrupt table can be made to cost this process everything it has rather than one bad answer.
constexpr size_t kMaximumChain = 1u << 22;

// Somewhere for a read to land before it is looked at or copied on.
//
// Made at mount rather than per operation, because one costs a pageset, a reservation and a
// mapping.
class Staging {
public:
  Staging()
      : pages_(base::PagesetRef::create(kStagingSize)),
        reservation_(base::Vmar::reserve(kCurrentAddressSpace, kStagingSize)) {
    pages_.alloc(0, kStagingSize);
    bytes_ = reinterpret_cast<const uint8_t *>(
        reservation_.map(pages_, kStagingSize, MemoryPermissions::kReadWrite,
                         MemoryCache::kWriteBack, 0, reservation_.start()));
  }

  const uint8_t *bytes() const { return bytes_; }

  // Duplicated per read, because sending a handle gives it away and this buffer is wanted again.
  base::Pageset lend() const { return pages_.duplicate(PagesetRights::kAll); }

private:
  base::Pageset pages_;
  base::Vmar reservation_;
  const uint8_t *bytes_ = nullptr;
};

class StagingPool;

// A buffer taken from the pool, given back however the read that took it ends.
//
// A guard rather than a matching pair of calls because the paths below throw: a read that could not
// reach the caller's buffer used to leave the volume's one buffer marked busy forever, which was a
// mount that answered nothing again.
class Held {
public:
  Held(StagingPool &pool, size_t index) : pool_(&pool), index_(index) {}
  Held(Held &&other) noexcept : pool_(other.pool_), index_(other.index_) { other.pool_ = nullptr; }
  Held(const Held &) = delete;
  Held &operator=(const Held &) = delete;
  Held &operator=(Held &&) = delete;
  ~Held();

  Staging &operator*() const;
  Staging *operator->() const { return &**this; }

private:
  StagingPool *pool_;
  size_t index_;
};

class StagingAwaiter;

// The buffers one mounted volume reads through, and whoever is waiting for one.
//
// A read that finds them all taken waits rather than being answered kNotReady. Being told to come
// back is only useful to a caller that can choose when, and the callers this is being built for are
// page faults.
class StagingPool {
public:
  explicit StagingPool(base::Executor &executor) : executor_(executor) {
    buffers_.reserve(kStagingBuffers);
    for (size_t index = 0; index < kStagingBuffers; ++index) {
      buffers_.push_back(std::make_unique<Staging>());
      free_[freeCount_++] = index;
    }
  }

  base::Executor &executor() { return executor_; }
  Staging &at(size_t index) { return *buffers_[index]; }

  // A buffer if one is free, or kNone.
  static constexpr size_t kNone = ~size_t{0};

  size_t take() {
    if (!freeCount_) {
      return kNone;
    }

    return free_[--freeCount_];
  }

  // Handed straight to the longest-waiting read if there is one, rather than marked free and taken
  // again: a read arriving in between would otherwise take the buffer somebody was woken for.
  //
  // Cannot fail and cannot allocate, because ~Held is what calls it.
  void release(size_t index) noexcept;

  void wait(StagingAwaiter &awaiter) { waiting_.push_back(&awaiter); }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Staging>> buffers_;

  // A fixed list rather than a growable one, because giving a buffer back must not be able to fail:
  // it happens in a destructor, on the way out of a read that may itself be failing.
  size_t free_[kStagingBuffers] = {};
  size_t freeCount_ = 0;

  std::deque<StagingAwaiter *> waiting_;
};

// Waits for a buffer and answers with it held.
class StagingAwaiter {
public:
  explicit StagingAwaiter(StagingPool &pool) : pool_(pool) {}

  bool await_ready() {
    index_ = pool_.take();
    return index_ != StagingPool::kNone;
  }

  void await_suspend(std::coroutine_handle<> handle) {
    handle_ = handle;
    pool_.wait(*this);
  }

  Held await_resume() const { return Held(pool_, index_); }

  void grant(size_t index) {
    index_ = index;
    pool_.executor().ready(handle_);
  }

private:
  StagingPool &pool_;
  std::coroutine_handle<> handle_;
  size_t index_ = StagingPool::kNone;
};

void StagingPool::release(size_t index) noexcept {
  if (waiting_.empty()) {
    free_[freeCount_++] = index;
    return;
  }

  auto *next = waiting_.front();
  waiting_.pop_front();
  next->grant(index);
}

Held::~Held() {
  if (pool_) {
    pool_->release(index_);
  }
}

Staging &Held::operator*() const { return pool_->at(index_); }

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
// kernel hands it over as a pageset and it is read in place rather than copied out. The same shape
// the Device Manager uses on the same pageset, for the same reason.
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

// The caller's memory, mapped from the page its offset falls in.
//
// A pageset arriving over a channel says nothing about how large it is -- there is no call to ask
// -- so this is where a buffer too small for what was asked says so: the mapping fails and the
// throw becomes an error reply. The reservation is returned beside the address because it is what
// unmaps, and the copy has to happen before it does.
struct Landing {
  base::Vmar reservation;
  uint8_t *at = nullptr;
};

Landing land(PagesetHandle buffer, uint64_t bufferOffset, uint32_t length) {
  auto first = bufferOffset & ~uint64_t{kPageSize - 1};
  auto within = static_cast<size_t>(bufferOffset - first);
  auto span = (within + length + kPageSize - 1) & ~size_t{kPageSize - 1};

  Landing landing;
  landing.reservation = base::Vmar::reserve(kCurrentAddressSpace, span);
  landing.at = reinterpret_cast<uint8_t *>(landing.reservation.map(
                   base::PagesetRef(buffer), span, MemoryPermissions::kReadWrite,
                   MemoryCache::kWriteBack, first, landing.reservation.start())) +
               within;

  return landing;
}

// Everything one mounted volume needs, held for as long as this process runs: what it is called,
// how to read it, what its geometry says, and the one buffer reads land in.
struct Mount {
  std::string name;
  ChannelHandle channel;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  std::unique_ptr<StagingPool> staging;
  fat::Geometry geometry;
};

// Reads `count` blocks into the staging buffer, looping over short transfers. False means the
// volume would not answer, which is reported by the caller in terms of what it was reading.
base::Async<bool> readBlocks(Mount &mount, Staging &staging, uint64_t block, uint32_t count) {
  for (uint32_t done = 0; done < count;) {
    auto lent = staging.lend();

    auto request = mount.block->readRequest();
    request.setBlock(block + done);
    request.setCount(count - done);
    request.setOffset(uint64_t{done} * mount.geometry.bytesPerBlock);
    request.handles.buffer = lent.handle();
    lent.release();

    auto answer = co_await request.send();
    if (!answer.ok()) {
      printf("Reading %u block(s) at %llu of %s failed with %ld.\n", count - done,
             static_cast<unsigned long long>(block + done), mount.name.c_str(),
             static_cast<long>(answer.status()));
      co_return false;
    }

    auto moved = answer.results().getTransferred();
    if (!moved || (moved > count - done)) {
      printf("%s answered a read of %u block(s) with %u.\n", mount.name.c_str(), count - done,
             moved);
      co_return false;
    }

    done += moved;
  }

  co_return true;
}

// The clusters a file or a directory occupies, in order.
//
// Walked once and kept, rather than followed again on every read. What that costs is four bytes per
// cluster of an open file, which at this volume's cluster size is a megabyte of chain for every
// half gigabyte of file -- the trade to revisit when there is a file that large, and the reason for
// the ceiling rather than a loop that trusts the table.
base::Async<std::vector<uint32_t>> chainOf(Mount &mount, Staging &staging, uint32_t first) {
  std::vector<uint32_t> chain;

  // A file of no length is written with no first cluster, which is not a broken chain but an empty
  // one.
  if (!first) {
    co_return chain;
  }

  std::vector<uint8_t> table(mount.geometry.bytesPerBlock);
  uint64_t cached = 0;
  bool anyCached = false;

  for (auto cluster = first; mount.geometry.holds(cluster);) {
    chain.push_back(cluster);
    if (chain.size() > kMaximumChain) {
      printf("A cluster chain on %s does not end.\n", mount.name.c_str());
      chain.clear();
      co_return chain;
    }

    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(mount.geometry, cluster, block, offset);

    // One block of the table holds a run of consecutive entries, and a chain laid out in order
    // walks that run -- so the common case reads the table once per several hundred clusters.
    if (!anyCached || (block != cached)) {
      if (!co_await readBlocks(mount, staging, block, 1)) {
        chain.clear();
        co_return chain;
      }

      memcpy(table.data(), staging.bytes(), table.size());
      cached = block;
      anyCached = true;
    }

    auto next = fat::readEntry(table.data(), offset);
    if ((next >= fat::kEndOfChain) || (next == fat::kBadCluster) || (next == cluster)) {
      break;
    }

    cluster = next;
  }

  co_return chain;
}

class Volume;

// A directory, decoded once and held.
//
// Its entries are read where it is opened rather than where it is first asked about, which is what
// lets every handler here answer without waiting: the coroutine that opens a directory is already
// reading a disk, and doing it there rather than lazily is what keeps `list` and `open` from each
// needing a way to wait. It is read only, so there is nothing to go stale; writing is where this
// becomes a cache with a rule rather than a copy.
class Directory : public rpc::Directory::Service {
public:
  Directory(Volume &volume, std::vector<fat::Entry> entries)
      : volume_(volume), entries_(std::move(entries)) {}

  base::rpc::Handled open(OpenContext context) override;
  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;

  base::rpc::Handled list(ListContext context) override {
    if (!listEntries(context.results(), entries_, context.params().getCursor())) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  const fat::Entry *find(const char *name, bool directory) const {
    return findEntry(entries_, name, directory);
  }

  Volume &volume_;
  std::vector<fat::Entry> entries_;
};

class File : public rpc::File::Service {
public:
  File(Volume &volume, std::vector<uint32_t> chain, uint64_t size)
      : volume_(volume), chain_(std::move(chain)), size_(size) {}

  base::rpc::Handled info(InfoContext context) override {
    context.results().setSize(size_);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override;

private:
  Volume &volume_;
  std::vector<uint32_t> chain_;
  uint64_t size_;
};

// One mounted volume and everything served out of it.
//
// Nothing here is ever destroyed. A directory or a file handed out is reachable for as long as the
// caller holds its channel, and a service that outlives every caller has nothing to collect them
// against -- this process ends when the machine has no further use for it, and what it holds goes
// with it.
class Volume {
public:
  Volume(base::Executor &executor, Mount mount) : executor_(executor), mount_(std::move(mount)) {}

  Mount &mount() { return mount_; }

  ChannelHandle serveDirectory(std::vector<fat::Entry> entries) {
    auto directory = std::make_unique<Directory>(*this, std::move(entries));
    auto pair = base::Channel::create();

    auto server =
        std::make_unique<rpc::Directory::Server>(executor_, pair.second.handle(), *directory);
    server->start();

    directories_.push_back(std::move(directory));
    directoryServers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

  ChannelHandle serveFile(std::vector<uint32_t> chain, uint64_t size) {
    auto file = std::make_unique<File>(*this, std::move(chain), size);
    auto pair = base::Channel::create();

    auto server = std::make_unique<rpc::File::Server>(executor_, pair.second.handle(), *file);
    server->start();

    files_.push_back(std::move(file));
    fileServers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

private:
  base::Executor &executor_;
  Mount mount_;
  std::vector<std::unique_ptr<Directory>> directories_;
  std::vector<std::unique_ptr<File>> files_;
  std::vector<std::unique_ptr<rpc::Directory::Server>> directoryServers_;
  std::vector<std::unique_ptr<rpc::File::Server>> fileServers_;
  std::vector<base::Channel> held_;
};

// The archive's side, which is the whole of a file system that is already in memory.
//
// Nothing here waits. The archive was mapped once at mount and every question about it is answered
// out of the tree built then, so unlike the FAT backend these handlers reply on the loop's own
// stack
// -- there is no staging buffer to contend for and no request in flight to be second behind.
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
  explicit ArchiveFile(archive::File file) : file_(file) {}

  base::rpc::Handled info(InfoContext context) override {
    context.results().setSize(file_.size);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto buffer = context.paramHandles.buffer;
    auto offset = context.params().getOffset();
    auto length = context.params().getLength();

    if (offset < file_.size) {
      auto available = file_.size - offset;
      if (length > available) {
        length = static_cast<uint32_t>(available);
      }
    } else {
      length = 0;
    }

    try {
      if (length) {
        auto landing = land(buffer, context.params().getBufferOffset(), length);
        memcpy(landing.at, static_cast<const uint8_t *>(file_.data) + offset, length);
      }
    } catch (const std::exception &thrown) {
      base::handleClose(buffer);
      printf("Reading out of the archive failed: %s.\n", thrown.what());
      context.fail(SystemCallError::kAccess);
      co_return;
    }

    base::handleClose(buffer);
    context.results().setTransferred(length);
    context.reply();
    co_return;
  }

private:
  archive::File file_;
};

// One mounted archive and everything served out of it. Nothing here is ever destroyed, for the
// reason Volume gives.
class ArchiveVolume {
public:
  ArchiveVolume(base::Executor &executor, Mapping mapping, std::string_view root)
      : executor_(executor), mapping_(std::move(mapping)), reader_(mapping_.base, mapping_.size) {
    built_ = tree_.build(reader_, root);
  }

  bool built() const { return built_; }
  const archive::Tree &tree() const { return tree_; }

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
    auto served = std::make_unique<ArchiveFile>(file);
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

// Reads every record of a directory, following its chain.
base::Async<bool> loadDirectory(Mount &mount, Staging &staging, uint32_t first,
                                fat::Scanner &scanner, std::vector<fat::Entry> &into) {
  auto chain = co_await chainOf(mount, staging, first);
  if (chain.empty()) {
    printf("A directory on %s occupies no clusters.\n", mount.name.c_str());
    co_return false;
  }

  auto perCluster = mount.geometry.bytesPerCluster();

  for (auto cluster : chain) {
    // A cluster larger than the staging buffer is read in pieces, and a scanner spanning them is
    // what makes a long name split across the boundary still decode.
    for (uint32_t done = 0; done < perCluster;) {
      auto want = perCluster - done;
      if (want > kStagingSize) {
        want = kStagingSize;
      }

      auto blocks = want / mount.geometry.bytesPerBlock;
      auto at = mount.geometry.blockOf(cluster) + done / mount.geometry.bytesPerBlock;
      if (!co_await readBlocks(mount, staging, at, blocks)) {
        co_return false;
      }

      if (!scanner.scan(staging.bytes(), want, into)) {
        co_return true;
      }

      done += want;
    }
  }

  co_return true;
}

base::rpc::Handled Directory::open(OpenContext context) {
  const auto *entry = find(context.params().getName().cStr(), false);
  if (!entry) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  auto &mount = volume_.mount();
  auto staging = co_await StagingAwaiter(*mount.staging);
  auto chain = co_await chainOf(mount, *staging, entry->cluster);

  // A file of some length whose chain came back empty is one the table could not be walked for.
  if (entry->size && chain.empty()) {
    context.fail(SystemCallError::kBadFormat);
    co_return;
  }

  context.handles.file = volume_.serveFile(std::move(chain), entry->size);
  context.reply();
  co_return;
}

base::rpc::Handled Directory::openDirectory(OpenDirectoryContext context) {
  const auto *entry = find(context.params().getName().cStr(), true);
  if (!entry) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  auto &mount = volume_.mount();
  auto staging = co_await StagingAwaiter(*mount.staging);

  fat::Scanner scanner;
  std::vector<fat::Entry> entries;
  auto read = co_await loadDirectory(mount, *staging, entry->cluster, scanner, entries);

  if (!read) {
    context.fail(SystemCallError::kBadFormat);
    co_return;
  }

  context.handles.directory = volume_.serveDirectory(std::move(entries));
  context.reply();
  co_return;
}

base::rpc::Handled File::read(ReadContext context) {
  auto buffer = context.paramHandles.buffer;
  auto offset = context.params().getOffset();
  auto length = context.params().getLength();
  auto bufferOffset = context.params().getBufferOffset();

  if (offset >= size_) {
    base::handleClose(buffer);
    context.results().setTransferred(0);
    context.reply();
    co_return;
  }

  auto available = size_ - offset;
  if (length > available) {
    length = static_cast<uint32_t>(available);
  }

  auto &mount = volume_.mount();
  auto staging = co_await StagingAwaiter(*mount.staging);

  auto perCluster = mount.geometry.bytesPerCluster();
  auto perBlock = mount.geometry.bytesPerBlock;
  uint32_t moved = 0;

  try {
    auto landing = land(buffer, bufferOffset, length);
    auto into = landing.at;

    while (moved < length) {
      auto at = offset + moved;
      auto index = static_cast<size_t>(at / perCluster);
      if (index >= chain_.size()) {
        break;
      }

      // The volume's own view of a file is a chain, and a chain laid down in order is a run of
      // consecutive clusters. Reading the run rather than a cluster at a time is the difference
      // between one request per four kilobytes and one per five hundred and twelve bytes.
      auto skip = static_cast<uint32_t>(at % perCluster);
      auto run = perCluster - skip;
      for (auto next = index + 1; (next < chain_.size()) && (run + perCluster <= kStagingSize);
           ++next) {
        if (chain_[next] != chain_[next - 1] + 1) {
          break;
        }

        run += perCluster;
      }

      auto want = length - moved;
      if (want > run) {
        want = run;
      }

      // The read begins part way into a block, so what has to fit in the staging buffer is the
      // wanted bytes plus that displacement rather than the wanted bytes alone.
      auto room = static_cast<uint32_t>(kStagingSize) - (skip % perBlock);
      if (want > room) {
        want = room;
      }

      // Whole blocks, because that is what the device moves: the read begins at the block the
      // wanted bytes begin in and takes as many as they reach into.
      auto blockSkip = skip / perBlock;
      auto blockCount = (skip % perBlock + want + perBlock - 1) / perBlock;
      if (!co_await readBlocks(mount, *staging, mount.geometry.blockOf(chain_[index]) + blockSkip,
                               blockCount)) {
        break;
      }

      memcpy(into + moved, staging->bytes() + (skip % perBlock), want);
      moved += want;
    }
  } catch (const std::exception &thrown) {
    base::handleClose(buffer);
    printf("Reading %s failed: %s.\n", mount.name.c_str(), thrown.what());
    context.fail(SystemCallError::kAccess);
    co_return;
  }

  base::handleClose(buffer);

  context.results().setTransferred(moved);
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
    // away the one handle it holds.
    for (auto &mounted : mounted_) {
      if (mounted.name == wanted) {
        context.handles.root = mounted.volume->serveDirectory(mounted.root);
        context.results().setLabel(mounted.label.c_str());
        context.reply();
        co_return;
      }
    }

    if (wanted == kArchiveSource) {
      if (archive_) {
        context.handles.root = archive_->serveDirectory(archive::Tree::kRoot);
      } else if (!mountArchive()) {
        context.fail(SystemCallError::kBadFormat);
        co_return;
      } else {
        context.handles.root = archive_->serveDirectory(archive::Tree::kRoot);
      }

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

    Mount mount;
    mount.name = wanted;
    mount.channel = opened.handles.volume;
    mount.transport =
        std::make_unique<base::rpc::Client>(executor_, mount.channel, rpc::Block::kInterfaceId);
    mount.block = std::make_unique<rpc::Block::Client>(*mount.transport);
    mount.transport->start();

    auto described = co_await mount.block->infoRequest().send();
    if (!described.ok()) {
      printf("Asking %s about itself failed with %ld.\n", wanted.c_str(),
             static_cast<long>(described.status()));
      retired_.push_back(std::move(mount));
      context.fail(described.status());
      co_return;
    }

    try {
      mount.staging = std::make_unique<StagingPool>(executor_);
    } catch (const std::exception &thrown) {
      printf("Mounting %s failed: %s.\n", wanted.c_str(), thrown.what());
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    // Held for the rest of this, which reads the boot block and then the root directory through it.
    // Nothing else can be asking of this volume yet: it is not mounted until this returns.
    auto staging = co_await StagingAwaiter(*mount.staging);

    // The block size the volume reports rather than the one the boot block claims, checked against
    // each other below: they are two writers' opinions of the same number.
    if (!co_await readBlocks(mount, *staging, 0, 1)) {
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    const char *error = nullptr;
    if (!fat::readGeometry(staging->bytes(), kStagingSize, mount.geometry, error)) {
      printf("%s is not a volume this can read: %s.\n", wanted.c_str(), error);
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    if (mount.geometry.bytesPerBlock != described.results().getBlockSize()) {
      printf("%s says %u bytes to a block and its boot block says %u.\n", wanted.c_str(),
             described.results().getBlockSize(), mount.geometry.bytesPerBlock);
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    if (mount.geometry.bytesPerCluster() > kStagingSize) {
      printf("%s has clusters of %u bytes, which is more than one read moves.\n", wanted.c_str(),
             mount.geometry.bytesPerCluster());
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    printf("%s is FAT32: %u clusters of %u bytes, root at %u.\n", wanted.c_str(),
           mount.geometry.clusterCount, mount.geometry.bytesPerCluster(),
           mount.geometry.rootCluster);

    auto root = mount.geometry.rootCluster;
    auto volume = std::make_unique<Volume>(executor_, std::move(mount));

    fat::Scanner scanner;
    std::vector<fat::Entry> entries;
    if (!co_await loadDirectory(volume->mount(), *staging, root, scanner, entries)) {
      retiredVolumes_.push_back(std::move(volume));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // The record in the root directory is what a rename rewrites, so it wins; the boot block's copy
    // is what was written when the volume was made, and is the fallback rather than the answer.
    auto label = scanner.label().empty() ? volume->mount().geometry.bootLabel : scanner.label();
    printf("%s calls itself \"%s\".\n", wanted.c_str(), label.c_str());

    context.results().setLabel(label.c_str());
    context.handles.root = volume->serveDirectory(entries);
    mounted_.push_back({wanted, std::move(volume), std::move(entries), label});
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
    std::vector<fat::Entry> root;
    std::string label;
  };

  std::vector<Mounted> mounted_;

  // What a mount that failed leaves behind. A started rpc::Client is read by a detached coroutine
  // holding a reference to it, so destroying one the executor still has a binding for is the hazard
  // base/rpc/server.h describes -- and a volume that would not mount is rare enough that holding
  // its channel forever costs nothing worth reclaiming.
  std::vector<Mount> retired_;
  std::vector<std::unique_ptr<Volume>> retiredVolumes_;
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
