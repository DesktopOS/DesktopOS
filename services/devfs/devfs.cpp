/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devices as names in /dev
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/random.h>
#include <base/system/time.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/name.h>
#include <iterator>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string_view>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <utility>
#include <vector>

// A file system of devices: one directory, fixed when the program is built, whose names open as
// Streams rather than Files. The namespace mounts it at /dev. See services/files.md#devices.
//
// A device is a name and what reading and writing it do. There are no device numbers: the C library
// opens a name and talks to the Stream it is given, so nothing outside this program needs to know
// which device it is.
namespace desktop::filesystem {
namespace {

// The one source this mounts, as for TmpFs: a name rather than a device, and what the namespace's
// mount table shows as the source.
constexpr const char *kSource = "devfs";
constexpr const char *kFormat = "devfs";
constexpr const char *kLabel = "dev";

// The most a read returns, which the C library never asks past (kStreamChunk in
// library/base-cpp/files.cpp), so a reply fits a channel message.
constexpr uint32_t kLongestRead = 32 * 1024;

constexpr uint64_t kRootInode = 1;

// Seconds since the epoch, or zero, which means unknown, if the clock cannot say.
uint64_t now() {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kRealtime, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return nanoseconds / 1000000000;
}

// What a device does with the bytes it is given and asked for.
enum class Behavior {
  // Reads end at once and writes are discarded.
  kNull,

  // Reads return bytes from the kernel's generator, which getentropy also reads; see
  // kernel/random.md. Writes are discarded rather than mixed in, since adding to the generator
  // needs a right this program does not hold.
  kRandom,
};

struct Device {
  const char *name;
  Behavior behavior;
  uint64_t inode;

  // Set from when this program started, so `ls -l` shows a date rather than the epoch. A later
  // Directory.setModified, as `touch` sends, replaces it.
  uint64_t modified = 0;
};

// Every device there is. Listed in this order.
Device devices[] = {
    {"null", Behavior::kNull, kRootInode + 1},
    {"urandom", Behavior::kRandom, kRootInode + 2},
};

Device *find(const char *name) {
  auto found = std::find_if(std::begin(devices), std::end(devices),
                            [name](const Device &device) { return sameName(device.name, name); });
  return (found == std::end(devices)) ? nullptr : found;
}

// One opened device. Not a terminal, never waits, and has no readiness event, which tells the
// caller it is always ready.
class DeviceStream : public rpc::Stream::Service {
public:
  DeviceStream(const Device &device, bool readOnly) : device_(device), readOnly_(readOnly) {}

  base::rpc::Handled write(WriteContext context) override {
    if (readOnly_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    context.results().setWritten(static_cast<uint32_t>(context.params().getData().size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto count = std::min(context.params().getCount(), kLongestRead);
    if (device_.behavior == Behavior::kNull) {
      count = 0;
    }

    auto data = context.results().initData(count);
    if (count &&
        (base::randomRead(data.begin(), count, kDeadlineNever) != SystemCallError::kSuccess)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.results().setEvent(::ReadEvent::NONE);
    context.reply();
    co_return;
  }

  base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled setMode(SetModeContext context) override {
    context.results().setAccepted(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(0);
    context.results().setRows(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    context.results().setAccepted(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled releaseForeground(ReleaseForegroundContext context) override {
    context.results().setAccepted(false);
    context.reply();
    co_return;
  }

private:
  const Device &device_;
  bool readOnly_;
};

class DirectoryService;

// The channels this program serves, and whether it may be written.
//
// There is one, since there is one source. Nothing in it is destroyed before the program ends.
class Volume {
public:
  // Both defined after the services, which must be complete types to destroy the channels.
  explicit Volume(base::Executor &executor);
  ~Volume();

  // Whether devices refuse writes. Set by the first mount asking for it and never cleared, as for a
  // volume on a device.
  bool readOnly() const { return readOnly_; }
  void restrict() { readOnly_ = true; }

  uint64_t modified() const { return modified_; }

  ChannelHandle serveDirectory();
  ChannelHandle serveDevice(const Device &device);

private:
  // One served channel and the service answering it. The server is declared after its service so it
  // is destroyed first.
  template <typename Service, typename Server> struct Served {
    std::unique_ptr<Service> service;
    std::unique_ptr<Server> server;

    // The caller has gone and no call is still being answered, so destroying this is safe.
    bool over() const { return server->finished() && server->idle(); }
  };

  // Destroys the channels whose callers have gone. Queued rather than run from Server::onEnded,
  // which runs inside the server's own loop.
  static void reapSoon(void *state);
  base::Task reap();

  base::Executor &executor_;
  bool readOnly_ = false;
  bool reaping_ = false;
  uint64_t modified_ = now();

  std::vector<Served<DirectoryService, rpc::Directory::Server>> directoryChannels_;
  std::vector<Served<DeviceStream, rpc::Stream::Server>> deviceChannels_;
};

// The one directory. Names are matched ignoring case, as on every other mount.
class DirectoryService : public rpc::Directory::Service {
public:
  explicit DirectoryService(Volume &volume) : volume_(volume) {}

  base::rpc::Handled open(OpenContext context) override {
    auto *device = find(context.params().getName().cStr());
    if (!device) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.file = base::Channel(volume_.serveDevice(*device));
    context.results().setStream(true);
    context.results().setModified(device->modified);
    context.results().setInode(device->inode);
    context.reply();
    co_return;
  }

  // kInvalid for a device, the answer every format gives for a name that is there but is not a
  // directory.
  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    context.fail(find(context.params().getName().cStr()) ? SystemCallError::kInvalid
                                                         : SystemCallError::kNotFound);
    co_return;
  }

  base::rpc::Handled readLink(ReadLinkContext context) override {
    context.fail(find(context.params().getName().cStr()) ? SystemCallError::kInvalid
                                                         : SystemCallError::kNotFound);
    co_return;
  }

  // One batch holds them all.
  base::rpc::Handled list(ListContext context) override {
    auto total = static_cast<uint32_t>(std::size(devices));
    auto cursor = context.params().getCursor();
    if (cursor > total) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto listed = context.results().initEntries(total - cursor);
    for (uint32_t index = cursor; index < total; ++index) {
      const auto &device = devices[index];
      auto entry = listed[index - cursor];
      entry.setName(device.name);
      entry.setKind(::Kind::STREAM);
      entry.setModified(device.modified);
      entry.setReadOnly(volume_.readOnly());
      entry.setInode(device.inode);
    }

    context.results().setNext(total);
    context.results().setMore(false);
    context.reply();
    co_return;
  }

  // Read-only, since it takes no names, although its devices may be written.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setModified(volume_.modified());
    context.results().setReadOnly(true);
    context.results().setInode(kRootInode);
    context.reply();
    co_return;
  }

  base::rpc::Handled create(CreateContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled createLink(CreateLinkContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled remove(RemoveContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Accepted, so `touch /dev/null` succeeds as it does elsewhere. The time is kept until the
  // program ends.
  base::rpc::Handled setModified(SetModifiedContext context) override {
    auto *device = find(context.params().getName().cStr());
    if (!device) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (volume_.readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    device->modified = context.params().getModified();
    context.reply();
    co_return;
  }

  // The names never change.
  base::rpc::Handled watch(WatchContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  Volume &volume_;
};

Volume::Volume(base::Executor &executor) : executor_(executor) {}

Volume::~Volume() = default;

ChannelHandle Volume::serveDirectory() {
  auto service = std::make_unique<DirectoryService>(*this);
  auto pair = base::Channel::create();

  auto server =
      std::make_unique<rpc::Directory::Server>(executor_, std::move(pair.second), *service);
  server->onEnded(&Volume::reapSoon, this);
  server->start();

  directoryChannels_.push_back({std::move(service), std::move(server)});
  return pair.first.release();
}

ChannelHandle Volume::serveDevice(const Device &device) {
  auto service = std::make_unique<DeviceStream>(device, readOnly_);
  auto pair = base::Channel::create();

  auto server = std::make_unique<rpc::Stream::Server>(executor_, std::move(pair.second), *service);
  server->onEnded(&Volume::reapSoon, this);
  server->start();

  deviceChannels_.push_back({std::move(service), std::move(server)});
  return pair.first.release();
}

void Volume::reapSoon(void *state) {
  auto &volume = *static_cast<Volume *>(state);
  if (!volume.reaping_) {
    volume.reaping_ = true;
    volume.executor_.spawn(volume.reap());
  }
}

base::Task Volume::reap() {
  reaping_ = false;
  std::erase_if(directoryChannels_, [](const auto &channel) { return channel.over(); });
  std::erase_if(deviceChannels_, [](const auto &channel) { return channel.over(); });
  co_return;
}

class Mounter : public rpc::FileSystem::Service {
public:
  explicit Mounter(Volume &volume) : volume_(volume) {}

  base::rpc::Handled probe(ProbeContext context) override {
    auto recognised = ours(context);

    context.results().setRecognised(recognised);
    context.results().setLabel(recognised ? kLabel : "");
    context.results().setIdentifier(recognised ? kSource : "");
    context.results().setFormat(recognised ? kFormat : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (context.params().getReadOnly()) {
      volume_.restrict();
    }

    context.handles.root = base::Channel(volume_.serveDirectory());
    context.results().setLabel(kLabel);
    context.results().setIdentifier(kSource);
    context.results().setFormat(kFormat);
    context.results().setReadOnly(volume_.readOnly());
    context.reply();
    co_return;
  }

  // Nothing is stored, so there is nothing to write.
  base::rpc::Handled flush(FlushContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.reply();
    co_return;
  }

  // No space at all, and a file for each device, so `df` shows /dev as empty rather than failing.
  base::rpc::Handled space(SpaceContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.results().setBlockSize(0x1000);
    context.results().setTotalBlocks(0);
    context.results().setFreeBlocks(0);
    context.results().setFiles(std::size(devices));
    context.reply();
    co_return;
  }

private:
  template <typename Context> static bool ours(Context &context) {
    return std::string_view(context.params().getSource().cStr()) == kSource;
  }

  Volume &volume_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Mounter &mounter)
      : executor_(executor), mounter_(mounter) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::FileSystem::Server>(
        executor_, context.paramHandles.client.take(), mounter_);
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

int main(int, char *[], char *[]) {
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

  try {
    desktop::filesystem::Volume volume(executor);
    for (auto &device : desktop::filesystem::devices) {
      device.modified = volume.modified();
    }

    desktop::filesystem::Mounter mounter(volume);
    desktop::filesystem::ProviderImplementation answering(executor, mounter);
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
