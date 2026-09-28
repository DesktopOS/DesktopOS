/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Volumes
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Exposes partitions as Block services. Requests are checked against the partition
// bounds and translated by its starting block. Devices come from Device Manager;
// this service needs no System authority or direct hardware access.
namespace desktop::volumes {
namespace {

// Both partitioning schemes are read, since both are used: UEFI machines use a GUID partition
// table, and the Raspberry Pi firmware reads only a master boot record. A GPT is identified by a
// protective MBR whose single entry covers the disk; any other MBR is read as an MBR. See
// kernel/boot.md.
constexpr size_t kRecordSize = 512;
constexpr size_t kTableOffset = 446;
constexpr size_t kEntrySize = 16;
constexpr unsigned kEntryCount = 4;
constexpr size_t kSignatureOffset = 510;

// Within one entry.
constexpr size_t kTypeOffset = 4;
constexpr size_t kFirstBlockOffset = 8;
constexpr size_t kBlockCountOffset = 12;

// A slot with no type is unused, so a table with one partition does not describe three zero-block
// partitions.
constexpr uint8_t kTypeEmpty = 0x00;

// The protective MBR entry type for a GPT disk: one entry covering the disk, so a tool that only
// understands MBR sees no free space.
constexpr uint8_t kTypeProtective = 0xee;

// The GUID partition table, starting in the block after the MBR. Its header gives the entry array's
// location and entry size, but only the standard layout is supported: the array directly after the
// header, within what one read returns.
constexpr size_t kGptHeaderBlock = 1;
constexpr size_t kGptHeaderSize = 92;
constexpr size_t kGptSignatureSize = 8;
constexpr uint8_t kGptSignature[kGptSignatureSize] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};

// Within the header.
constexpr size_t kGptHeaderSizeOffset = 12;
constexpr size_t kGptHeaderChecksumOffset = 16;
constexpr size_t kGptEntryBlockOffset = 72;
constexpr size_t kGptEntryCountOffset = 80;
constexpr size_t kGptEntrySizeOffset = 84;
constexpr size_t kGptEntryChecksumOffset = 88;

// Within one entry. An all-zero type is an unused slot, as a zero type byte is in an MBR; most of
// the array is unused, since it is sized once.
constexpr size_t kGptTypeSize = 16;
constexpr size_t kGptFirstBlockOffset = 32;
constexpr size_t kGptLastBlockOffset = 40;

// The layout accepted, which every partitioning tool writes: 128 entries of 128 bytes after the
// header. The bound keeps the read below fixed in size.
constexpr uint32_t kGptMaxEntryCount = 128;
constexpr uint32_t kGptMaxEntrySize = 128;

// The block sizes whose partition tables are read. Both tables count in the device's own blocks, so
// the MBR is the first 512 bytes of block 0, the GPT header begins block 1 and its array block 2;
// 512 and 4096 are the sizes disks are made with, NVMe namespaces formatted for 4 KiB included.
constexpr uint32_t kSmallestBlock = 512;
constexpr uint32_t kLargestBlock = 4096;

// How much of the front of a disk holds its tables: an MBR, a GPT header and the whole entry array.
constexpr size_t frontBytes(uint32_t blockSize) {
  return (kGptHeaderBlock + 1) * blockSize + kGptMaxEntryCount * kGptMaxEntrySize;
}

// A buffer for the front of a disk at the largest block size, rounded up to pages. One read rather
// than three, since the array is checksummed as a whole.
constexpr size_t kBufferSize = 0x6000;
static_assert(kBufferSize >= frontBytes(kLargestBlock),
              "the front of a disk has to fit in the buffer it is read into");

uint32_t readLittle(const uint8_t *from) {
  return static_cast<uint32_t>(from[0]) | (static_cast<uint32_t>(from[1]) << 8) |
         (static_cast<uint32_t>(from[2]) << 16) | (static_cast<uint32_t>(from[3]) << 24);
}

uint64_t readLittle64(const uint8_t *from) {
  return static_cast<uint64_t>(readLittle(from)) |
         (static_cast<uint64_t>(readLittle(from + 4)) << 32);
}

// The standard CRC-32 a GPT uses for its header and entry array, computed bitwise: it covers 17 KiB
// once per disk at boot, so a lookup table would cost more than it saves.
uint32_t checksum(const uint8_t *from, size_t size) {
  uint32_t value = 0xffffffff;
  for (size_t at = 0; at < size; ++at) {
    value ^= from[at];
    for (unsigned bit = 0; bit < 8; ++bit) {
      value = (value >> 1) ^ (0xedb88320 & -(value & 1));
    }
  }

  return ~value;
}

// One block device, held open for the life of the process: the volumes carved from it forward to
// it, so its channel and client outlive discovery.
struct Disk {
  std::string name;
  base::Channel channel;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  bool readOnly = false;
  ::Medium medium = ::Medium::UNKNOWN;
  bool active = true;
};

// One partition, served as a Block.
//
// Every method forwards to the underlying disk with the partition's first block added. The bounds
// check matters: a holder of this effectively holds the disk's channel, and the offset is all that
// confines it to the partition.
class Volume : public rpc::Block::Service {
public:
  Volume(Disk &disk, uint64_t first, uint64_t count) : disk_(disk), first_(first), count_(count) {}

  base::rpc::Handled info(InfoContext context) override {
    if (!disk_.active) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setBlockSize(disk_.blockSize);
    context.results().setBlockCount(count_);
    context.results().setReadOnly(disk_.readOnly);
    context.results().setMedium(disk_.medium);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    // Taken from the context before anything can fail, since a handler that fails without taking it
    // leaks the handle.
    auto buffer = context.paramHandles.buffer;
    auto block = context.params().getBlock();
    auto count = context.params().getCount();

    if (!disk_.active) {
      base::handleClose(buffer);
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (!within(block, count)) {
      base::handleClose(buffer);
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto request = disk_.block->readRequest();
    request.setBlock(first_ + block);
    request.setCount(count);
    request.setOffset(context.params().getOffset());
    request.handles.buffer = buffer;

    auto answer = co_await request.send();
    if (!disk_.active) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setTransferred(answer.results().getTransferred());
    context.reply();
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    auto buffer = context.paramHandles.buffer;
    auto block = context.params().getBlock();
    auto count = context.params().getCount();

    if (!disk_.active) {
      base::handleClose(buffer);
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (!within(block, count)) {
      base::handleClose(buffer);
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto request = disk_.block->writeRequest();
    request.setBlock(first_ + block);
    request.setCount(count);
    request.setOffset(context.params().getOffset());
    request.handles.buffer = buffer;

    auto answer = co_await request.send();
    if (!disk_.active) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setTransferred(answer.results().getTransferred());
    context.reply();
    co_return;
  }

  // Forwarded as is, since a device cannot flush part of its cache.
  //
  // So flushing one volume flushes every other volume on the same disk. That leaks no information
  // and grants no control, and the alternative, refusing to flush partitioned disks, would leave no
  // volume able to guarantee ordering.
  base::rpc::Handled flush(FlushContext context) override {
    if (!disk_.active) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto answer = co_await disk_.block->flushRequest().send();
    if (!disk_.active) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  // Subtraction rather than `block + count <= count_`, since that sum could overflow and make a
  // request past the end appear to fit.
  bool within(uint64_t block, uint32_t count) const {
    return (block <= count_) && (count <= count_ - block);
  }

  Disk &disk_;
  uint64_t first_;
  uint64_t count_;
};

class Registry : public rpc::VolumeRegistry::Service {
public:
  Registry(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  // Opens "devices", lists the block class, and reads each disk's partition table.
  //
  // One coroutine rather than a task per disk. The block drivers queue concurrent requests, so this
  // could fan out, but it would save only one sector read's latency per disk at the cost of a join.
  base::Task discover() {
    auto request = registry_.openRequest();
    request.setName("devices");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("The partition layer could not reach the device manager: %ld.",
                              static_cast<long>(opened.status()));
      executor_.stop();
      co_return;
    }

    devicesTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service,
                                                            rpc::DeviceRegistry::kInterfaceId);
    devices_ = std::make_unique<rpc::DeviceRegistry::Client>(*devicesTransport_);
    devicesTransport_->start();

    auto watchRequest = devices_->watchRequest();
    watchRequest.setClass("block");
    watchRequest.setGeneration(0);

    auto watched = co_await watchRequest.send();
    if (!watched.ok()) {
      desktop::base::logError("Listing block devices failed with %ld.",
                              static_cast<long>(watched.status()));
      executor_.stop();
      co_return;
    }

    deviceGeneration_ = watched.results().getGeneration();
    for (auto listedName : watched.results().getDevices()) {
      (void)co_await scanDisk(listedName.cStr());
    }

    desktop::base::logInfo("The partition layer found %u volume(s) on %u disk(s).",
                           static_cast<unsigned>(volumes_.size()),
                           static_cast<unsigned>(disks_.size()));
    executor_.stop();
  }

  void startWatching() { executor_.spawn(watchDevices()); }

  base::rpc::Handled list(ListContext context) override {
    std::vector<const Named *> active;
    for (const auto &volume : volumes_) {
      if (volume.active) {
        active.push_back(&volume);
      }
    }

    auto names = context.results().initVolumes(static_cast<unsigned>(active.size()));
    for (unsigned index = 0; index < active.size(); ++index) {
      names.set(index, active[index]->name.c_str());
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled open(OpenContext context) override {
    std::string wanted = context.params().getName().cStr();

    Named *named = nullptr;
    for (auto &candidate : volumes_) {
      if (candidate.active && (candidate.name == wanted)) {
        named = &candidate;
        break;
      }
    }

    // Not logged: a file system is asked about every source, including ones that are not volumes,
    // and answers by trying to open it, so unknown names are normal.
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // One channel per caller, answered here rather than passed on. Unlike the Device Manager, which
    // tells a driver about a caller, the partition layer replies itself.
    auto pair = base::Channel::create();
    auto server =
        std::make_unique<rpc::Block::Server>(executor_, pair.second.handle(), *named->volume);
    server->start();

    servers_.push_back(std::move(server));
    held_.push_back(std::move(pair.second));

    context.handles.volume = pair.first.release();
    context.reply();
    co_return;
  }

  base::rpc::Handled describe(DescribeContext context) override {
    std::string wanted = context.params().getName().cStr();
    for (const auto &volume : volumes_) {
      if (volume.active && (volume.name == wanted)) {
        context.results().setMedium(volume.disk->medium);
        context.reply();
        co_return;
      }
    }

    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    auto generation = context.params().getGeneration();
    if (generation == generation_) {
      auto signal = base::Channel::create();
      volumeWaiters_.push_back(std::move(signal.first));
      (void)co_await base::Awaitable(executor_, signal.second.handle());
    }

    std::vector<const Named *> active;
    for (const auto &volume : volumes_) {
      if (volume.active) {
        active.push_back(&volume);
      }
    }

    context.results().setGeneration(generation_);
    auto names = context.results().initVolumes(static_cast<unsigned>(active.size()));
    for (unsigned index = 0; index < active.size(); ++index) {
      names.set(index, active[index]->name.c_str());
    }

    context.reply();
    co_return;
  }

private:
  struct Named {
    std::string name;
    std::unique_ptr<Volume> volume;
    Disk *disk = nullptr;
    bool active = true;
  };

  base::Async<bool> scanDisk(std::string name) {
    auto openRequest = devices_->openRequest();
    openRequest.setName(name.c_str());

    auto device = co_await openRequest.send();
    if (!device.ok()) {
      desktop::base::logError("Opening %s failed with %ld.", name.c_str(),
                              static_cast<long>(device.status()));
      co_return false;
    }

    auto disk = std::make_unique<Disk>();
    disk->name = name;
    disk->channel = base::Channel(base::ChannelRef(device.handles.device));
    disk->transport = std::make_unique<base::rpc::Client>(executor_, disk->channel.handle(),
                                                          rpc::Block::kInterfaceId);
    disk->block = std::make_unique<rpc::Block::Client>(*disk->transport);
    disk->transport->start();

    auto described = co_await disk->block->infoRequest().send();
    if (!described.ok()) {
      desktop::base::logError("Querying %s failed with %ld.", name.c_str(),
                              static_cast<long>(described.status()));
      co_return false;
    }

    disk->blockSize = described.results().getBlockSize();
    disk->blockCount = described.results().getBlockCount();
    disk->readOnly = described.results().getReadOnly();
    disk->medium = described.results().getMedium();

    auto blockSize = disk->blockSize;
    if ((blockSize >= kSmallestBlock) && (blockSize <= kLargestBlock) &&
        !(blockSize & (blockSize - 1))) {
      auto buffer = base::PagesetRef::create(kBufferSize);
      buffer.alloc(0, kBufferSize);
      auto vmar = base::Vmar::reserve(kCurrentAddressSpace, kBufferSize);
      auto record = reinterpret_cast<const uint8_t *>(
          vmar.map(buffer, kBufferSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                   vmar.start()));

      // The start of the disk rather than its first block, since a GPT is a header and an array
      // after the MBR, and the array is checksummed as a whole. A shorter disk is read as far as it
      // goes.
      auto wanted = (frontBytes(blockSize) + blockSize - 1) / blockSize;
      auto blocks = static_cast<uint32_t>(std::min<uint64_t>(wanted, disk->blockCount));
      auto copy = buffer.duplicate(PagesetRights::kAll);
      auto readRequest = disk->block->readRequest();
      readRequest.setBlock(0);
      readRequest.setCount(blocks);
      readRequest.setOffset(0);
      readRequest.handles.buffer = copy.handle();

      auto answer = co_await readRequest.send();
      copy.release();
      if (!answer.ok() || (answer.results().getTransferred() != blocks)) {
        desktop::base::logError("Reading the front of %s failed with %ld.", name.c_str(),
                                static_cast<long>(answer.status()));
        co_return false;
      }

      cut(*disk, record, blocks);
    } else {
      desktop::base::logInfo("%s is %u bytes to a block, whose partition tables are not read.",
                             name.c_str(), blockSize);
    }

    disks_.push_back(std::move(disk));
    co_return true;
  }

  base::Task watchDevices() {
    for (;;) {
      auto request = devices_->watchRequest();
      request.setClass("block");
      request.setGeneration(deviceGeneration_);
      auto watched = co_await request.send();
      if (!watched.ok()) {
        desktop::base::logError("Watching block devices failed with %ld.",
                                static_cast<long>(watched.status()));
        co_return;
      }

      std::vector<std::string> current;
      for (auto name : watched.results().getDevices()) {
        current.emplace_back(name.cStr());
      }

      for (auto &disk : disks_) {
        if (disk->active &&
            (std::find(current.begin(), current.end(), disk->name) == current.end())) {
          withdraw(*disk);
        }
      }

      for (const auto &name : current) {
        auto found = std::find_if(disks_.begin(), disks_.end(), [&](const auto &disk) {
          return disk->active && (disk->name == name);
        });
        if (found == disks_.end()) {
          (void)co_await scanDisk(name);
        }
      }

      deviceGeneration_ = watched.results().getGeneration();
    }
  }

  void withdraw(Disk &disk) {
    disk.active = false;
    bool changed = false;
    for (auto &volume : volumes_) {
      if (volume.active && (volume.disk == &disk)) {
        volume.active = false;
        changed = true;
      }
    }

    disk.block.reset();
    disk.transport.reset();
    disk.channel = {};
    if (changed) {
      membershipChanged();
    }
    desktop::base::logInfo("Withdrew the volumes on %s.", disk.name.c_str());
  }

  void membershipChanged() {
    ++generation_;
    volumeWaiters_.clear();
  }

  // Adds one volume after checking its bounds against the disk. `where` says which table and slot
  // it came from, for the log line recording how the disk was read.
  void take(Disk &disk, uint64_t first, uint64_t count, const char *where, unsigned index) {
    // A partition table is disk-supplied data, so it is checked rather than trusted. An entry
    // extending past the device would otherwise become a volume whose bounds check accepts blocks
    // the device lacks.
    if (!count || (first >= disk.blockCount) || (count > disk.blockCount - first)) {
      desktop::base::logWarning("%s %s %u lies outside the disk and is ignored.", disk.name.c_str(),
                                where, index);
      return;
    }

    std::string name = "volume/" + std::to_string(nextVolumeIndex_++);
    desktop::base::logInfo("%s is %s %s %u: %llu blocks at %llu.", name.c_str(), disk.name.c_str(),
                           where, index, static_cast<unsigned long long>(count),
                           static_cast<unsigned long long>(first));

    volumes_.push_back(
        {std::move(name), std::make_unique<Volume>(disk, first, count), &disk, true});
    membershipChanged();
  }

  // A protective MBR: a single entry of the protective type covering the disk. Anything else,
  // including a protective entry alongside real ones, is read as an MBR, since no tool writes that
  // layout and there is no correct interpretation.
  static bool isProtective(const uint8_t *record) {
    if (record[kTableOffset + kTypeOffset] != kTypeProtective) {
      return false;
    }

    for (unsigned index = 1; index < kEntryCount; ++index) {
      if (record[kTableOffset + index * kEntrySize + kTypeOffset] != kTypeEmpty) {
        return false;
      }
    }

    return true;
  }

  // Carves a GPT into volumes. `front` is the first `blocks` blocks of the disk, as many as hold
  // the largest table accepted; a disk shorter than its claimed table has no readable table.
  void cutGuidTable(Disk &disk, const uint8_t *front, uint32_t blocks) {
    if (blocks <= kGptHeaderBlock) {
      desktop::base::logWarning("%s is too short for the partition table it announces.",
                                disk.name.c_str());
      return;
    }

    const size_t blockSize = disk.blockSize;
    const auto *header = front + kGptHeaderBlock * blockSize;
    if (memcmp(header, kGptSignature, kGptSignatureSize)) {
      desktop::base::logWarning("%s has a protective MBR but no GUID partition table.",
                                disk.name.c_str());
      return;
    }

    auto headerSize = readLittle(header + kGptHeaderSizeOffset);
    if ((headerSize < kGptHeaderSize) || (headerSize > kRecordSize)) {
      desktop::base::logWarning("%s has an invalid %u-byte partition table header.",
                                disk.name.c_str(), headerSize);
      return;
    }

    // The header checksum covers the header with that field zeroed, so it is computed over a copy.
    // A header that fails its checksum is not used, since the device may be wrong about it.
    uint8_t checked[kRecordSize];
    memcpy(checked, header, headerSize);
    memset(checked + kGptHeaderChecksumOffset, 0, sizeof(uint32_t));
    if (checksum(checked, headerSize) != readLittle(header + kGptHeaderChecksumOffset)) {
      desktop::base::logWarning("%s has a partition table header with a bad checksum.",
                                disk.name.c_str());
      return;
    }

    auto entryBlock = readLittle64(header + kGptEntryBlockOffset);
    auto entryCount = readLittle(header + kGptEntryCountOffset);
    auto entrySize = readLittle(header + kGptEntrySizeOffset);
    if ((entryBlock != kGptHeaderBlock + 1) || (entryCount > kGptMaxEntryCount) ||
        (entrySize < kGptFirstBlockOffset + 2 * sizeof(uint64_t)) ||
        (entrySize > kGptMaxEntrySize)) {
      desktop::base::logWarning("%s has an unsupported partition table layout.", disk.name.c_str());
      return;
    }

    size_t arraySize = static_cast<size_t>(entryCount) * entrySize;
    if (entryBlock * blockSize + arraySize > static_cast<size_t>(blocks) * blockSize) {
      desktop::base::logWarning("%s is too short for its partition table.", disk.name.c_str());
      return;
    }

    const auto *entries = front + entryBlock * blockSize;
    if (checksum(entries, arraySize) != readLittle(header + kGptEntryChecksumOffset)) {
      desktop::base::logWarning("%s has a partition table with a bad checksum.", disk.name.c_str());
      return;
    }

    for (uint32_t index = 0; index < entryCount; ++index) {
      const auto *entry = entries + static_cast<size_t>(index) * entrySize;

      bool used = false;
      for (size_t at = 0; at < kGptTypeSize; ++at) {
        used = used || entry[at];
      }

      if (!used) {
        continue;
      }

      auto first = readLittle64(entry + kGptFirstBlockOffset);
      auto last = readLittle64(entry + kGptLastBlockOffset);
      take(disk, first, last < first ? 0 : last - first + 1, "partition", index);
    }
  }

  // Carves the start of one disk into volumes. An MBR without a signature is an unpartitioned disk,
  // which is normal (blank or unformatted media), so it is logged at debug rather than as an error.
  void cut(Disk &disk, const uint8_t *front, uint32_t blocks) {
    if ((front[kSignatureOffset] != 0x55) || (front[kSignatureOffset + 1] != 0xaa)) {
      desktop::base::logDebug("%s has no partition table.", disk.name.c_str());
      return;
    }

    if (isProtective(front)) {
      cutGuidTable(disk, front, blocks);
      return;
    }

    for (unsigned index = 0; index < kEntryCount; ++index) {
      const auto *entry = front + kTableOffset + index * kEntrySize;
      if (entry[kTypeOffset] == kTypeEmpty) {
        continue;
      }

      desktop::base::logDebug("%s record entry %u is of type %02x.", disk.name.c_str(), index,
                              entry[kTypeOffset]);
      take(disk, readLittle(entry + kFirstBlockOffset), readLittle(entry + kBlockCountOffset),
           "record entry", index);
    }
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> devicesTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> devices_;
  std::vector<std::unique_ptr<Disk>> disks_;
  std::vector<Named> volumes_;
  std::vector<std::unique_ptr<rpc::Block::Server>> servers_;
  std::vector<base::Channel> held_;
  std::vector<base::Channel> volumeWaiters_;
  uint64_t deviceGeneration_ = 0;
  uint64_t generation_ = 1;
  uint64_t nextVolumeIndex_ = 0;
};

// Called by the Loader when someone opens this service's name.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Registry &registry)
      : executor_(executor), registry_(registry) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::VolumeRegistry::Server>(
        executor_, context.paramHandles.client, registry_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Registry &registry_;
  std::vector<std::unique_ptr<rpc::VolumeRegistry::Server>> callers_;
};
} // namespace
} // namespace desktop::volumes

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::volumes::Registry registry(executor, bootstrap);

  try {
    // Read the tables first, then serve, on the one executor, as the Device Manager enumerates
    // before serving. The Loader is inside the open() that started this process, waiting for the
    // connect below, so the first list() sees every volume.
    desktop::volumes::ProviderImplementation answering(executor, registry);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    executor.spawn(registry.discover());
    executor.run();

    server.start();
    registry.startWatching();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not read the disks: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
