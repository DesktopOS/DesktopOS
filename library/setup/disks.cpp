/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Disks, partitions and what they hold
 *   Desktop Setup Library
 **********************************************************/
#include "disks.h"

#include <algorithm>
#include <base/registry.h>
#include <base/timer.h>
#include <cctype>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

namespace desktop::setup {
namespace {

// How often, and how many times, mountedAgain() looks.
constexpr std::chrono::milliseconds kMountPause{100};
constexpr unsigned kMountAttempts = 300;
} // namespace

std::string lower(std::string text) {
  for (auto &character : text) {
    character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

bool sameText(std::string_view left, std::string_view right) {
  return lower(std::string(left)) == lower(std::string(right));
}

const char *mediumName(::Medium medium) {
  switch (medium) {
  case ::Medium::MEMORY:
    return "RAM disk";
  case ::Medium::VIRTIO:
    return "Virtual";
  case ::Medium::ATA:
    return "SATA";
  case ::Medium::USB:
    return "USB";
  case ::Medium::NVME:
    return "NVMe";
  default:
    return "-";
  }
}

std::string sizeText(uint64_t bytes) {
  char text[32];
  if (bytes >= (uint64_t{1} << 30)) {
    snprintf(text, sizeof(text), "%.1f GB", static_cast<double>(bytes) / (1 << 30));
  } else {
    snprintf(text, sizeof(text), "%llu MB", static_cast<unsigned long long>(bytes >> 20));
  }
  return text;
}

bool parseSize(std::string_view text, uint64_t &into) {
  uint64_t value = 0;
  auto [rest, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if ((error != std::errc()) || !value) {
    return false;
  }
  text.remove_prefix(static_cast<size_t>(rest - text.data()));
  while (text.starts_with(' ')) {
    text.remove_prefix(1);
  }
  auto unit = lower(std::string(text));
  if (unit.ends_with('b')) {
    unit.pop_back();
  }
  auto shift = (unit == "m") ? 20 : (unit == "g") ? 30 : (unit == "t") ? 40 : 0;
  if (!shift || (value > (UINT64_MAX >> shift))) {
    return false;
  }
  into = value << shift;
  return true;
}

bool isFat(const Mount &mount) { return lower(mount.format).starts_with("fat"); }

base::Async<bool> Services::connect() {
  auto registryChannel = base::connectRegistry();
  if (!registryChannel.valid()) {
    co_return report_.fail("started without a channel to the services");
  }

  registryTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(registryChannel),
                                                           rpc::ServiceRegistry::kInterfaceId);
  registry_ = std::make_unique<rpc::ServiceRegistry::Client>(*registryTransport_);
  registryTransport_->start();

  auto volumes = co_await open("volumes");
  auto vfs = co_await open("vfs");
  if (!volumes.valid() || !vfs.valid()) {
    co_return false;
  }

  volumesTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(volumes),
                                                          rpc::VolumeRegistry::kInterfaceId);
  volumes_ = std::make_unique<rpc::VolumeRegistry::Client>(*volumesTransport_);
  volumesTransport_->start();

  vfsTransport_ =
      std::make_unique<base::rpc::Client>(executor_, std::move(vfs), rpc::Vfs::kInterfaceId);
  vfs_ = std::make_unique<rpc::Vfs::Client>(*vfsTransport_);
  vfsTransport_->start();
  co_return true;
}

base::Async<base::Channel> Services::open(const char *name) {
  auto request = registry_->openRequest();
  request.setName(name);
  auto opened = co_await request.send();
  if (!opened.ok()) {
    report_.fail("could not reach the %s service (%ld)", name, static_cast<long>(opened.status()));
    co_return base::Channel();
  }
  co_return opened.handles.service.take();
}

namespace {
// Every volume the VFS knows. Both lists are needed, or neither is used: a slot missing from them
// would look empty to an install.
base::Async<SystemCallError> readMounts(Services &services, std::vector<Mount> &into) {
  auto mounts = co_await services.vfs().mountsRequest().send();
  if (!mounts.ok()) {
    co_return mounts.status();
  }
  auto spares = co_await services.vfs().spareSystemsRequest().send();
  if (!spares.ok()) {
    co_return spares.status();
  }
  for (auto mount : mounts.results().getMounts()) {
    into.push_back({mount.getTarget().cStr(), mount.getSource().cStr(), mount.getFormat().cStr(),
                    mount.getLabel().cStr(), mount.getIdentifier().cStr(),
                    lower(mount.getSeal().cStr()), mount.getReadOnly(), mount.getUserVolume()});
  }
  for (auto system : spares.results().getSystems()) {
    into.push_back({std::string(), system.getSource().cStr(), system.getFormat().cStr(),
                    system.getLabel().cStr(), system.getIdentifier().cStr(),
                    lower(system.getSeal().cStr()), true});
  }
  co_return SystemCallError::kSuccess;
}
} // namespace

base::Async<bool> survey(Services &services, Survey &into) {
  auto status = co_await readMounts(services, into.mounts);
  if (status != SystemCallError::kSuccess) {
    co_return services.report().fail("reading the mount table failed (%ld)",
                                     static_cast<long>(status));
  }

  // /User is a link to the user volume's mount point.
  char link[512];
  auto length = readlink("/User", link, sizeof(link) - 1);
  std::string user = length > 0 ? std::string(link, static_cast<size_t>(length)) : std::string();
  for (const auto &mount : into.mounts) {
    if (mount.target == "/Desktop") {
      into.system = &mount;
    } else if (!user.empty() && (mount.target == user)) {
      into.user = &mount;
    }
  }

  auto disks = co_await services.volumes().disksRequest().send();
  if (!disks.ok()) {
    co_return services.report().fail("listing disks failed (%ld)",
                                     static_cast<long>(disks.status()));
  }
  for (auto disk : disks.results().getDisks()) {
    into.disks.push_back({disk.getName().cStr(), disk.getMedium(), disk.getModel().cStr(),
                          disk.getBlockSize(), disk.getBlockCount(), disk.getReadOnly(),
                          disk.getScheme(), disk.getFirstUsable(), disk.getEndUsable(),
                          disk.getTable()});
  }

  auto listed = co_await services.volumes().listRequest().send();
  if (!listed.ok()) {
    co_return services.report().fail("listing partitions failed (%ld)",
                                     static_cast<long>(listed.status()));
  }
  for (auto name : listed.results().getVolumes()) {
    auto request = services.volumes().describeRequest();
    request.setName(name);
    auto described = co_await request.send();
    if (!described.ok()) {
      continue;
    }

    auto place = described.results().getDescription();
    Partition partition;
    partition.name = name.cStr();
    partition.disk = place.getDisk().cStr();
    partition.medium = place.getMedium();
    partition.gpt = place.getScheme() == ::Scheme::GPT;
    partition.firstBlock = place.getFirstBlock();
    partition.blockCount = place.getBlockCount();
    partition.blockSize = place.getBlockSize();
    partition.mbrType = place.getMbrType();
    partition.typeGuid = place.getTypeGuid().cStr();
    partition.uniqueGuid = place.getUniqueGuid().cStr();
    partition.label = place.getName().cStr();
    for (auto &mount : into.mounts) {
      if (mount.source != partition.name) {
        continue;
      }
      partition.mount = &mount;
      if (partition.gpt && (partition.typeGuid == kEspType) && isFat(mount)) {
        auto space = services.vfs().spaceRequest();
        space.setTarget(mount.target.c_str());
        if (auto room = co_await space.send(); room.ok()) {
          mount.free = room.results().getFreeBlocks() * room.results().getBlockSize();
        }
      }
    }
    into.partitions.push_back(std::move(partition));
  }
  co_return true;
}

const Partition *find(const Survey &survey, std::string_view named) {
  // A path is compared as the VFS lists mounts, with links such as /User followed.
  std::string target(named);
  if (named.starts_with("/")) {
    char resolved[PATH_MAX];
    if (realpath(target.c_str(), resolved)) {
      target = resolved;
    }
    while ((target.size() > 1) && target.ends_with("/")) {
      target.pop_back();
    }
  }

  for (const auto &partition : survey.partitions) {
    if ((partition.name == named) ||
        (!partition.uniqueGuid.empty() && sameText(partition.uniqueGuid, named)) ||
        (partition.mount && !target.empty() && (partition.mount->target == target))) {
      return &partition;
    }
  }
  return nullptr;
}

const Disk *findDisk(const Survey &survey, std::string_view named) {
  for (const auto &disk : survey.disks) {
    if (disk.name == named) {
      return &disk;
    }
  }
  return nullptr;
}

std::vector<const Partition *> partitionsOf(const Survey &survey, const Disk &disk) {
  std::vector<const Partition *> on;
  for (const auto &partition : survey.partitions) {
    if (partition.disk == disk.name) {
      on.push_back(&partition);
    }
  }
  std::sort(on.begin(), on.end(), [](const Partition *left, const Partition *right) {
    return left->firstBlock < right->firstBlock;
  });
  return on;
}

base::Async<std::unique_ptr<Mount>> mountedAgain(Services &services, const Partition &was) {
  auto timer = base::Timer::create();
  for (unsigned attempt = 0; attempt < kMountAttempts; ++attempt) {
    if (attempt) {
      timer.setAfter(kMountPause);
      (void)co_await base::Awaitable(services.executor(), timer.handle());
    }
    auto listed = co_await services.volumes().listRequest().send();
    if (!listed.ok()) {
      continue;
    }
    std::string name;
    for (auto volume : listed.results().getVolumes()) {
      auto request = services.volumes().describeRequest();
      request.setName(volume);
      auto described = co_await request.send();
      if (!described.ok()) {
        continue;
      }
      auto place = described.results().getDescription();
      if ((place.getDisk() == was.disk.c_str()) && (place.getFirstBlock() == was.firstBlock) &&
          (place.getBlockCount() == was.blockCount)) {
        name = volume.cStr();
      }
    }
    if (name.empty()) {
      continue;
    }

    std::vector<Mount> mounts;
    if (co_await readMounts(services, mounts) != SystemCallError::kSuccess) {
      continue;
    }
    for (auto &mount : mounts) {
      if (mount.source == name) {
        co_return std::make_unique<Mount>(std::move(mount));
      }
    }
  }
  co_return nullptr;
}

Blocks::Blocks(Services &services, base::Channel channel, uint32_t size)
    : blockSize(size), report(services.report()) {
  transport = std::make_unique<base::rpc::Client>(services.executor(), std::move(channel),
                                                  rpc::Block::kInterfaceId);
  block = std::make_unique<rpc::Block::Client>(*transport);
  transport->start();
}

base::Async<std::unique_ptr<Buffer>> borrow(Blocks &disk, size_t size) {
  auto request = disk.block->allocateRequest();
  request.setSize(size);
  auto lent = co_await request.send();
  base::Pageset pages = lent.ok() ? lent.handles.pages.take() : base::Pageset{};
  if (!lent.ok() || (pages.size() < size)) {
    disk.report.fail("a partition would not lend a buffer (%ld)", static_cast<long>(lent.status()));
    co_return nullptr;
  }

  auto buffer = std::make_unique<Buffer>();
  buffer->id = lent.results().getBuffer();
  buffer->size = size;
  buffer->pages = std::move(pages);
  buffer->vmar = base::Vmar::reserve(kCurrentAddressSpace, size);
  buffer->bytes = reinterpret_cast<uint8_t *>(
      buffer->vmar.map(buffer->pages, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                       0, buffer->vmar.start()));
  co_return buffer;
}

base::Async<bool> transfer(Blocks &disk, bool writing, uint64_t offset, uint64_t size,
                           const Buffer &buffer) {
  uint64_t done = 0;
  while (done < size) {
    auto first = (offset + done) / disk.blockSize;
    auto count = static_cast<uint32_t>((size - done) / disk.blockSize);

    uint32_t transferred = 0;
    if (writing) {
      auto request = disk.block->writeRequest();
      request.setBlock(first);
      request.setCount(count);
      request.setBuffer(buffer.id);
      request.setOffset(done);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return disk.report.fail("writing at byte %llu failed (%ld)",
                                   static_cast<unsigned long long>(offset + done),
                                   static_cast<long>(answer.status()));
      }
      transferred = answer.results().getTransferred();
    } else {
      auto request = disk.block->readRequest();
      request.setBuffer(buffer.id);
      auto segment = request.initSegments(1)[0];
      segment.setBlock(first);
      segment.setCount(count);
      segment.setOffset(done);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return disk.report.fail("reading at byte %llu failed (%ld)",
                                   static_cast<unsigned long long>(offset + done),
                                   static_cast<long>(answer.status()));
      }
      transferred = answer.results().getTransferred();
    }

    if (!transferred) {
      co_return disk.report.fail("a transfer at byte %llu moved nothing",
                                 static_cast<unsigned long long>(offset + done));
    }
    done += uint64_t{transferred} * disk.blockSize;
  }
  co_return true;
}

base::Async<bool> flush(Blocks &disk, const std::string &name) {
  auto flushed = co_await disk.block->flushRequest().send();
  if (!flushed.ok()) {
    co_return disk.report.fail("flushing %s failed (%ld)", name.c_str(),
                               static_cast<long>(flushed.status()));
  }
  co_return true;
}

base::Async<bool> discard(Blocks &disk, uint64_t first, uint64_t end) {
  auto at = first;
  while (at < end) {
    auto request = disk.block->discardRequest();
    auto range = request.initRanges(1)[0];
    range.setBlock(at);
    range.setCount(end - at);
    auto answer = co_await request.send();
    if (!answer.ok() || !answer.results().getDiscarded()) {
      if (answer.status() != SystemCallError::kNoCall) {
        disk.report.fail("discarding blocks %llu to %llu failed (%ld)",
                         static_cast<unsigned long long>(at), static_cast<unsigned long long>(end),
                         static_cast<long>(answer.status()));
      }
      co_return false;
    }
    at += answer.results().getDiscarded();
  }
  co_return true;
}
} // namespace desktop::setup
