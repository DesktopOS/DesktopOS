/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Partitions
 *   Desktop System Utilities
 **********************************************************/
#include "partitions.h"

#include <algorithm>
#include <base/registry.h>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <unistd.h>

namespace desktop::partitions {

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

bool isFat(const Mount &mount) { return lower(mount.format).starts_with("fat"); }

base::Async<bool> Services::connect() {
  auto registryChannel = base::connectRegistry();
  if (!registryChannel.valid()) {
    fprintf(stderr, "%s: started without a channel to the services.\n", program_);
    co_return false;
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
    fprintf(stderr, "%s: could not reach the %s service (%ld).\n", program_, name,
            static_cast<long>(opened.status()));
    co_return base::Channel();
  }
  co_return opened.handles.service.take();
}

base::Async<bool> survey(Services &services, Survey &into) {
  auto mounts = co_await services.vfs().mountsRequest().send();
  if (!mounts.ok()) {
    fprintf(stderr, "%s: reading the mount table failed (%ld).\n", services.program(),
            static_cast<long>(mounts.status()));
    co_return false;
  }
  for (auto mount : mounts.results().getMounts()) {
    into.mounts.push_back({mount.getTarget().cStr(), mount.getSource().cStr(),
                           mount.getFormat().cStr(), mount.getLabel().cStr(),
                           mount.getIdentifier().cStr(), lower(mount.getSeal().cStr()),
                           mount.getReadOnly(), mount.getUserVolume()});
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

  auto listed = co_await services.volumes().listRequest().send();
  if (!listed.ok()) {
    fprintf(stderr, "%s: listing partitions failed (%ld).\n", services.program(),
            static_cast<long>(listed.status()));
    co_return false;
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
    for (const auto &mount : into.mounts) {
      if (mount.source == partition.name) {
        partition.mount = &mount;
      }
    }
    into.partitions.push_back(std::move(partition));
  }
  co_return true;
}

void printPartitions(const Survey &survey,
                     const std::function<std::string(const Partition &)> &roles) {
  printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s\n", "PARTITION", "DISK", "MEDIUM", "SIZE",
         "GPT NAME", "UNIQUE GUID", "CONTENTS");
  for (const auto &partition : survey.partitions) {
    std::string contents = "-";
    if (partition.mount) {
      contents = partition.mount->format + " \"" + partition.mount->label + "\" at " +
                 partition.mount->target;
      if (!partition.mount->seal.empty()) {
        contents += ", sealed " + partition.mount->seal.substr(0, 12);
      }
    }
    std::string notes;
    if (survey.system && (partition.name == survey.system->source)) {
      notes += " [running system]";
    }
    if (survey.user && (partition.name == survey.user->source)) {
      notes += " [/User]";
    }
    if (partition.mount && partition.mount->userVolume) {
      notes += " [user volume]";
    }
    if (partition.gpt && (partition.typeGuid == kEspType)) {
      notes += " [EFI system]";
    }
    if (roles) {
      notes += roles(partition);
    }
    printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s%s\n", partition.name.c_str(),
           partition.disk.c_str(), mediumName(partition.medium),
           sizeText(partition.bytes()).c_str(),
           partition.label.empty() ? "-" : partition.label.c_str(),
           partition.uniqueGuid.empty() ? "-" : partition.uniqueGuid.c_str(), contents.c_str(),
           notes.c_str());
  }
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
        (partition.mount && (partition.mount->target == target))) {
      return &partition;
    }
  }
  return nullptr;
}

base::Async<std::unique_ptr<Mount>> mountedAgain(Services &services, const Partition &was,
                                                 unsigned attempts, long pause) {
  timespec interval{0, pause};
  for (unsigned attempt = 0; attempt < attempts; ++attempt, nanosleep(&interval, nullptr)) {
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

    auto mounts = co_await services.vfs().mountsRequest().send();
    if (!mounts.ok()) {
      continue;
    }
    for (auto mount : mounts.results().getMounts()) {
      if (mount.getSource() == name.c_str()) {
        co_return std::make_unique<Mount>(
            Mount{mount.getTarget().cStr(), mount.getSource().cStr(), mount.getFormat().cStr(),
                  mount.getLabel().cStr(), mount.getIdentifier().cStr(),
                  lower(mount.getSeal().cStr()), mount.getReadOnly()});
      }
    }
  }
  co_return nullptr;
}

Disk::Disk(base::Executor &executor, base::Channel channel, uint32_t size, const char *name)
    : blockSize(size), program(name) {
  transport =
      std::make_unique<base::rpc::Client>(executor, std::move(channel), rpc::Block::kInterfaceId);
  block = std::make_unique<rpc::Block::Client>(*transport);
  transport->start();
}

base::Async<std::unique_ptr<Buffer>> borrow(Disk &disk, size_t size) {
  auto request = disk.block->allocateRequest();
  request.setSize(size);
  auto lent = co_await request.send();
  base::Pageset pages = lent.ok() ? lent.handles.pages.take() : base::Pageset{};
  if (!lent.ok() || (pages.size() < size)) {
    fprintf(stderr, "%s: a partition would not lend a buffer (%ld).\n", disk.program,
            static_cast<long>(lent.status()));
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

base::Async<bool> transfer(Disk &disk, bool writing, uint64_t offset, uint64_t size,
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
        fprintf(stderr, "%s: writing at byte %llu failed (%ld).\n", disk.program,
                static_cast<unsigned long long>(offset + done), static_cast<long>(answer.status()));
        co_return false;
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
        fprintf(stderr, "%s: reading at byte %llu failed (%ld).\n", disk.program,
                static_cast<unsigned long long>(offset + done), static_cast<long>(answer.status()));
        co_return false;
      }
      transferred = answer.results().getTransferred();
    }

    if (!transferred) {
      fprintf(stderr, "%s: a transfer at byte %llu moved nothing.\n", disk.program,
              static_cast<unsigned long long>(offset + done));
      co_return false;
    }
    done += uint64_t{transferred} * disk.blockSize;
  }
  co_return true;
}

base::Async<bool> discard(Disk &disk, uint64_t first, uint64_t end) {
  auto at = first;
  while (at < end) {
    auto request = disk.block->discardRequest();
    auto range = request.initRanges(1)[0];
    range.setBlock(at);
    range.setCount(end - at);
    auto answer = co_await request.send();
    if (!answer.ok() || !answer.results().getDiscarded()) {
      if (answer.status() != SystemCallError::kNoCall) {
        fprintf(stderr, "%s: discarding blocks %llu to %llu failed (%ld).\n", disk.program,
                static_cast<unsigned long long>(at), static_cast<unsigned long long>(end),
                static_cast<long>(answer.status()));
      }
      co_return false;
    }
    at += answer.results().getDiscarded();
  }
  co_return true;
}
} // namespace desktop::partitions
