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

// Both partitioning schemes are read here, because both are in use: a UEFI machine wants a GUID
// partition table and the Raspberry Pi's firmware reads nothing but a master boot record. A GPT
// announces itself with a record whose one entry covers the disk and is of the protective type; a
// record without one is read as itself. See kernel/boot.md.
constexpr size_t kRecordSize = 512;
constexpr size_t kTableOffset = 446;
constexpr size_t kEntrySize = 16;
constexpr unsigned kEntryCount = 4;
constexpr size_t kSignatureOffset = 510;

// Within one entry.
constexpr size_t kTypeOffset = 4;
constexpr size_t kFirstBlockOffset = 8;
constexpr size_t kBlockCountOffset = 12;

// A slot of no type is unused, which is how a table with one partition in it says that the other
// three are not partitions of zero blocks.
constexpr uint8_t kTypeEmpty = 0x00;

// And what a record says when the real table is a GPT: one entry of this type, covering the disk,
// so that a reader which knows only this format sees no free space to write into.
constexpr uint8_t kTypeProtective = 0xee;

// The GUID partition table, which begins in the block behind the record. Its header states where
// the entry array is and how big an entry is, but only a table laid out the ordinary way is read:
// the array in the blocks directly behind the header, within what one read brings back.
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

// Within one entry. A type of all zeroes is an unused slot, the way a type byte of zero is in a
// record -- and the array is mostly unused slots, since it is sized once and never trimmed.
constexpr size_t kGptTypeSize = 16;
constexpr size_t kGptFirstBlockOffset = 32;
constexpr size_t kGptLastBlockOffset = 40;

// What this reader will accept, which is what any partitioning tool writes: 128 entries of 128
// bytes behind the header. The bound is what keeps the read below fixed in size.
constexpr uint32_t kGptMaxEntryCount = 128;
constexpr uint32_t kGptMaxEntrySize = 128;
constexpr uint64_t kGptMaxBlocks =
    kGptHeaderBlock + 1 + (kGptMaxEntryCount * kGptMaxEntrySize + kRecordSize - 1) / kRecordSize;

// A record is addressed in 512-byte units whatever the device's own block size is, so a device that
// does not agree has no table this can read. Both machines' virtio disks are 512.
constexpr uint32_t kRecordBlockSize = 512;

// Somewhere to read the front of a disk into: enough for a record, a GPT header and the whole
// entry array behind it, rounded up to pages because a pageset is pages. One read rather than three
// because the array is checksummed as a whole and a partial view of it cannot be checked.
constexpr size_t kBufferSize = 0x5000;
constexpr uint32_t kScanBlocks = static_cast<uint32_t>(kGptMaxBlocks);
static_assert(kBufferSize >= kScanBlocks * kRecordSize,
              "the front of a disk has to fit in the buffer it is read into");

uint32_t readLittle(const uint8_t *from) {
  return static_cast<uint32_t>(from[0]) | (static_cast<uint32_t>(from[1]) << 8) |
         (static_cast<uint32_t>(from[2]) << 16) | (static_cast<uint32_t>(from[3]) << 24);
}

uint64_t readLittle64(const uint8_t *from) {
  return static_cast<uint64_t>(readLittle(from)) |
         (static_cast<uint64_t>(readLittle(from + 4)) << 32);
}

// The checksum a GPT states over its header and over its entry array: the ordinary CRC-32, computed
// a bit at a time because it runs over seventeen kilobytes once per disk at boot and a table would
// cost more to keep than it saves.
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

// One block device, held open for as long as this process runs: the volumes cut out of it answer by
// forwarding to it, so its channel and its client outlive discovery. Nothing closes them, for the
// reason a service holds everything it is given -- this process ends when the machine has no
// further use for it, and what it holds goes with it.
struct Disk {
  std::string name;
  base::Channel channel;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  bool readOnly = false;
  bool active = true;
};

// One partition, as a Block.
//
// Every method forwards to the disk it was cut from with the partition's first block added, which
// is the whole of what a partition is. The bounds check is not politeness: a caller holding this
// holds the disk's channel at one remove, and the offset is the only thing between it and the rest
// of the disk.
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
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    // Taken out of the context before anything can go wrong, because a handler that fails without
    // taking it leaves a handle nothing closes.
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

  // Forwarded whole, there being no such thing as flushing part of a device.
  //
  // Which means a volume asking for one empties the cache of every other volume on the same disk as
  // well. That is not a leak -- it tells a caller nothing and lets it change nothing -- and the
  // alternative, refusing to flush a partitioned disk, would leave no volume able to promise
  // anything about ordering.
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
  // Subtraction rather than `block + count <= count_`, because that sum is where an unsigned
  // overflow turns a request past the end into one that looks like it lands inside.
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

  // Opens "devices", asks for the block class, and reads a partition table off each disk.
  //
  // One coroutine start to finish rather than a task per disk. It used to have to be: the block
  // drivers underneath took one request at a time and answered a second concurrent one kNotReady.
  // They queue now, so this could fan out -- and does not, because what it would save is the
  // latency of one sector read per disk and what it would cost is a join.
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

    // Quiet, because asking for a name this layer does not have is an ordinary thing now: a file
    // system is asked whether it reads every source there is, including the ones that were never
    // volumes, and the answer it gives comes from trying to open one.
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // One channel per caller, and this end of it is answered here rather than handed on. Unlike the
    // Device Manager, which tells a driver about a caller, the partition layer is what replies.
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
      desktop::base::logError("Asking %s about itself failed with %ld.", name.c_str(),
                              static_cast<long>(described.status()));
      co_return false;
    }

    disk->blockSize = described.results().getBlockSize();
    disk->blockCount = described.results().getBlockCount();
    disk->readOnly = described.results().getReadOnly();

    if (disk->blockSize == kRecordBlockSize) {
      auto buffer = base::PagesetRef::create(kBufferSize);
      buffer.alloc(0, kBufferSize);
      auto vmar = base::Vmar::reserve(kCurrentAddressSpace, kBufferSize);
      auto record = reinterpret_cast<const uint8_t *>(
          vmar.map(buffer, kBufferSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                   vmar.start()));

      // The front of the disk rather than its first block: a GUID partition table is a header and
      // an array behind the record, and the array is checksummed whole. A disk shorter than that
      // is read as far as it goes.
      auto blocks = static_cast<uint32_t>(std::min<uint64_t>(kScanBlocks, disk->blockCount));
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
      desktop::base::logInfo(
          "%s is %u bytes to a block, and a master boot record is addressed in %u.", name.c_str(),
          disk->blockSize, kRecordBlockSize);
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

  // One volume, once its bounds have been checked against the disk. `where` says which table and
  // slot it came from, for the log line that is the only record of how a disk was read.
  void take(Disk &disk, uint64_t first, uint64_t count, const char *where, unsigned index) {
    // A table is data the disk supplied, so it is checked rather than believed. An entry running
    // past the end of the device would otherwise become a volume whose bounds check passes on
    // blocks the device does not have.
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

  // A record whose only entry covers the disk and is of the protective type. Anything else is read
  // as a record in its own right, including a record with a protective entry beside real ones --
  // that is not a layout any tool writes, and guessing at it would be guessing.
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

  // Cuts a GUID partition table into volumes. `front` is the first kScanBlocks blocks of the disk,
  // and `blocks` how many of them were actually read -- a disk shorter than the table it claims to
  // carry has no table this can read.
  void cutGuidTable(Disk &disk, const uint8_t *front, uint32_t blocks) {
    if (blocks <= kGptHeaderBlock) {
      desktop::base::logWarning("%s is too short to hold the table it announces.",
                                disk.name.c_str());
      return;
    }

    const auto *header = front + kGptHeaderBlock * kRecordSize;
    if (memcmp(header, kGptSignature, kGptSignatureSize)) {
      desktop::base::logWarning("%s announces a GUID partition table and carries none.",
                                disk.name.c_str());
      return;
    }

    auto headerSize = readLittle(header + kGptHeaderSizeOffset);
    if ((headerSize < kGptHeaderSize) || (headerSize > kRecordSize)) {
      desktop::base::logWarning("%s states a %u-byte table header, which is not one.",
                                disk.name.c_str(), headerSize);
      return;
    }

    // The header's own checksum covers the header with that field zeroed, so it is computed over a
    // copy. A header this reader cannot check is a header it does not use: the whole point of
    // reading a table from a device is that the device may be lying about it.
    uint8_t checked[kRecordSize];
    memcpy(checked, header, headerSize);
    memset(checked + kGptHeaderChecksumOffset, 0, sizeof(uint32_t));
    if (checksum(checked, headerSize) != readLittle(header + kGptHeaderChecksumOffset)) {
      desktop::base::logWarning("%s carries a partition table header that does not check.",
                                disk.name.c_str());
      return;
    }

    auto entryBlock = readLittle64(header + kGptEntryBlockOffset);
    auto entryCount = readLittle(header + kGptEntryCountOffset);
    auto entrySize = readLittle(header + kGptEntrySizeOffset);
    if ((entryBlock != kGptHeaderBlock + 1) || (entryCount > kGptMaxEntryCount) ||
        (entrySize < kGptFirstBlockOffset + 2 * sizeof(uint64_t)) ||
        (entrySize > kGptMaxEntrySize)) {
      desktop::base::logWarning("%s lays its partition table out in a way this cannot read.",
                                disk.name.c_str());
      return;
    }

    size_t arraySize = static_cast<size_t>(entryCount) * entrySize;
    if (entryBlock * kRecordSize + arraySize > static_cast<size_t>(blocks) * kRecordSize) {
      desktop::base::logWarning("%s is too short to hold the partition table it states.",
                                disk.name.c_str());
      return;
    }

    const auto *entries = front + entryBlock * kRecordSize;
    if (checksum(entries, arraySize) != readLittle(header + kGptEntryChecksumOffset)) {
      desktop::base::logWarning("%s carries a partition table that does not check.",
                                disk.name.c_str());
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

  // Cuts the front of one disk into volumes. A record with no signature is not a partitioned disk,
  // which is an ordinary thing for a disk to be -- a blank or unformatted medium is one -- and so
  // is logged rather than treated as an error.
  void cut(Disk &disk, const uint8_t *front, uint32_t blocks) {
    if ((front[kSignatureOffset] != 0x55) || (front[kSignatureOffset + 1] != 0xaa)) {
      desktop::base::logDebug("%s carries no partition table.", disk.name.c_str());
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

// What the Loader says to this process when somebody opened its name.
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
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::volumes::Registry registry(executor, bootstrap);

  try {
    // Reading the tables first and answering afterwards, on the one executor, exactly as the Device
    // Manager enumerates before it answers. The Loader is inside the open() that started this
    // process and is waiting for the connect below, so nothing can ask anything until it is
    // answered -- which is what makes the first list() see every volume rather than none.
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

  desktop::base::logError("The partition layer's loop ended, which it should not have.");
  return 1;
}
