/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   File system
 *   Desktop Core Program
 **********************************************************/
#include "fat.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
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

// What one read of a volume moves. The driver underneath bounces every transfer through a four page
// pool it was given at bind, so a request larger than that comes back short rather than failing --
// which is why every loop below is written around `transferred` rather than around asking for the
// whole thing.
constexpr size_t kStagingSize = 4 * kPageSize;

// How many entries one list() answers with. A message is bounded and a directory is not.
constexpr uint32_t kListBatch = 64;

// A chain longer than this is a volume whose file allocation table loops, which is the one way a
// corrupt table can be made to cost this process everything it has rather than one bad answer.
constexpr size_t kMaximumChain = 1u << 22;

// A coroutine that can be awaited, which base::Task deliberately is not.
//
// A Task is detached: final_suspend destroys the frame and there is nowhere to record who was
// waiting, so nothing can be resumed when it finishes. Everything below reads a disk to answer a
// question -- what is in this directory, which clusters does this file occupy -- and each of those
// is asked from more than one handler. Writing them as coroutines that return a value is what keeps
// the reads in one place and the awaits at the point of the read.
//
// The frame lives until the awaiting expression ends, which is what makes co_await of a temporary
// of this type correct: the value is taken out of the promise in await_resume, and the destructor
// that runs at the end of the full expression is what frees the frame.
template <typename T> class Read {
public:
  struct promise_type;
  using Frame = std::coroutine_handle<promise_type>;

  struct promise_type {
    T value{};
    std::exception_ptr thrown;
    std::coroutine_handle<> waiter;

    Read get_return_object() noexcept { return Read(Frame::from_promise(*this)); }

    // Eager, unlike Task: this is called to get an answer, so running until it first has to wait is
    // what was asked for.
    std::suspend_never initial_suspend() const noexcept { return {}; }

    // Suspends rather than destroying, so the value survives to be taken, and hands control
    // straight to whoever was waiting rather than going back through the loop.
    struct Finish {
      bool await_ready() const noexcept { return false; }

      std::coroutine_handle<> await_suspend(Frame self) const noexcept {
        auto waiter = self.promise().waiter;
        return waiter ? waiter : std::noop_coroutine();
      }

      void await_resume() const noexcept {}
    };

    Finish final_suspend() noexcept { return {}; }
    void return_value(T produced) { value = std::move(produced); }

    // Kept rather than terminating on: a pageset that will not map and a message that will not
    // decode are both ordinary here, and the handler that awaited this is where they become an
    // error reply.
    void unhandled_exception() noexcept { thrown = std::current_exception(); }
  };

  explicit Read(Frame frame) noexcept : frame_(frame) {}
  Read(const Read &) = delete;
  Read &operator=(const Read &) = delete;
  ~Read() {
    if (frame_) {
      frame_.destroy();
    }
  }

  bool await_ready() const noexcept { return frame_.done(); }
  void await_suspend(std::coroutine_handle<> waiter) noexcept { frame_.promise().waiter = waiter; }

  T await_resume() {
    if (frame_.promise().thrown) {
      std::rethrow_exception(frame_.promise().thrown);
    }

    return std::move(frame_.promise().value);
  }

private:
  Frame frame_;
};

// Somewhere for a read to land before it is looked at or copied on.
//
// One per mounted volume rather than one per operation, because making one costs a pageset, a
// reservation and a mapping. The flag is what a second concurrent read of the same volume meets,
// and it answers kNotReady -- which is what the block driver under it already does with a second
// request, so this adds no rule that was not there.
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

  bool take() {
    if (busy_) {
      return false;
    }

    busy_ = true;
    return true;
  }

  void give() { busy_ = false; }

  const uint8_t *bytes() const { return bytes_; }

  // Duplicated per read, because sending a handle gives it away and this buffer is wanted again.
  base::Pageset lend() const { return pages_.duplicate(PagesetRights::kAll); }

private:
  base::Pageset pages_;
  base::Vmar reservation_;
  const uint8_t *bytes_ = nullptr;
  bool busy_ = false;
};

// Everything one mounted volume needs, held for as long as this process runs: what it is called,
// how to read it, what its geometry says, and the one buffer reads land in.
struct Mount {
  std::string name;
  ChannelHandle channel;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  std::unique_ptr<Staging> staging;
  fat::Geometry geometry;
};

// Reads `count` blocks into the staging buffer, looping over short transfers. False means the
// volume would not answer, which is reported by the caller in terms of what it was reading.
Read<bool> readBlocks(Mount &mount, uint64_t block, uint32_t count) {
  for (uint32_t done = 0; done < count;) {
    auto lent = mount.staging->lend();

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
Read<std::vector<uint32_t>> chainOf(Mount &mount, uint32_t first) {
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
      if (!co_await readBlocks(mount, block, 1)) {
        chain.clear();
        co_return chain;
      }

      memcpy(table.data(), mount.staging->bytes(), table.size());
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
    auto cursor = context.params().getCursor();
    if (cursor > entries_.size()) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto remaining = static_cast<uint32_t>(entries_.size()) - cursor;
    auto count = remaining < kListBatch ? remaining : kListBatch;

    auto listed = context.results().initEntries(count);
    for (uint32_t index = 0; index < count; ++index) {
      const auto &entry = entries_[cursor + index];
      listed[index].setName(entry.name.c_str());
      listed[index].setSize(entry.size);
      listed[index].setDirectory(entry.directory);
    }

    context.results().setNext(cursor + count);
    context.results().setMore(cursor + count < entries_.size());
    context.reply();
    co_return;
  }

private:
  // A volume cannot hold two names that differ only in case -- the format forbids it, being what
  // makes the match case insensitive in the first place -- so the first that matches is the only
  // one that can.
  const fat::Entry *find(const char *name, bool directory) const {
    for (const auto &entry : entries_) {
      if ((entry.directory == directory) && fat::sameName(entry.name, name)) {
        return &entry;
      }
    }

    return nullptr;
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

// Reads every record of a directory, following its chain.
Read<bool> loadDirectory(Mount &mount, uint32_t first, std::vector<fat::Entry> &into) {
  auto chain = co_await chainOf(mount, first);
  if (chain.empty()) {
    printf("A directory on %s occupies no clusters.\n", mount.name.c_str());
    co_return false;
  }

  fat::Scanner scanner;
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
      if (!co_await readBlocks(mount, at, blocks)) {
        co_return false;
      }

      if (!scanner.scan(mount.staging->bytes(), want, into)) {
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
  if (!mount.staging->take()) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  auto chain = co_await chainOf(mount, entry->cluster);
  mount.staging->give();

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
  if (!mount.staging->take()) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  std::vector<fat::Entry> entries;
  auto read = co_await loadDirectory(mount, entry->cluster, entries);
  mount.staging->give();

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
  if (!mount.staging->take()) {
    base::handleClose(buffer);
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  auto perCluster = mount.geometry.bytesPerCluster();
  auto perBlock = mount.geometry.bytesPerBlock;
  uint32_t moved = 0;

  try {
    // The caller's memory, mapped from the page its offset falls in. A pageset arriving over a
    // channel says nothing about how large it is, so this is where a buffer too small for what was
    // asked says so -- the map fails, and the throw becomes an error reply.
    auto first = bufferOffset & ~uint64_t{kPageSize - 1};
    auto within = static_cast<size_t>(bufferOffset - first);
    auto span = (within + length + kPageSize - 1) & ~size_t{kPageSize - 1};

    auto reservation = base::Vmar::reserve(kCurrentAddressSpace, span);
    auto into = reinterpret_cast<uint8_t *>(
                    reservation.map(base::PagesetRef(buffer), span, MemoryPermissions::kReadWrite,
                                    MemoryCache::kWriteBack, first, reservation.start())) +
                within;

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
      if (!co_await readBlocks(mount, mount.geometry.blockOf(chain_[index]) + blockSkip,
                               blockCount)) {
        break;
      }

      memcpy(into + moved, mount.staging->bytes() + (skip % perBlock), want);
      moved += want;
    }
  } catch (const std::exception &thrown) {
    mount.staging->give();
    base::handleClose(buffer);
    printf("Reading %s failed: %s.\n", mount.name.c_str(), thrown.what());
    context.fail(SystemCallError::kAccess);
    co_return;
  }

  mount.staging->give();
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

  base::rpc::Handled mount(MountContext context) override {
    std::string wanted = context.params().getVolume().cStr();

    if (!volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Mounted already, so the same root rather than a second reading of it.
    for (auto &mounted : mounted_) {
      if (mounted.name == wanted) {
        context.handles.root = mounted.volume->serveDirectory(mounted.root);
        context.reply();
        co_return;
      }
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
      mount.staging = std::make_unique<Staging>();
    } catch (const std::exception &thrown) {
      printf("Mounting %s failed: %s.\n", wanted.c_str(), thrown.what());
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    // The block size the volume reports rather than the one the boot block claims, checked against
    // each other below: they are two writers' opinions of the same number.
    if (!co_await readBlocks(mount, 0, 1)) {
      retired_.push_back(std::move(mount));
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    const char *error = nullptr;
    if (!fat::readGeometry(mount.staging->bytes(), kStagingSize, mount.geometry, error)) {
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

    std::vector<fat::Entry> entries;
    if (!co_await loadDirectory(volume->mount(), root, entries)) {
      retiredVolumes_.push_back(std::move(volume));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    context.handles.root = volume->serveDirectory(entries);
    mounted_.push_back({wanted, std::move(volume), std::move(entries)});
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
  };

  std::vector<Mounted> mounted_;

  // What a mount that failed leaves behind. A started rpc::Client is read by a detached coroutine
  // holding a reference to it, so destroying one the executor still has a binding for is the hazard
  // base/rpc/server.h describes -- and a volume that would not mount is rare enough that holding
  // its channel forever costs nothing worth reclaiming.
  std::vector<Mount> retired_;
  std::vector<std::unique_ptr<Volume>> retiredVolumes_;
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
