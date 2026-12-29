/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Volumes
 *   Desktop Core Program
 **********************************************************/
#include "bootentry.h"
#include "guidtable.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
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
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Exposes partitions as Block services. Requests are checked against the partition
// bounds and translated by its starting block. Devices come from Device Manager;
// this service needs no direct hardware access. Its System authority is for the
// firmware's boot entries, which name partitions.
namespace desktop::volumes {
namespace {

// The most ranges one Block.discard names, and segments one Block.read does (drivers/block.capnp).
constexpr unsigned kMostDiscardRanges = 256;
constexpr unsigned kMostReadSegments = 256;

// The firmware's boot variables, through the kernel.
class FirmwareVariables : public BootVariables {
public:
  SystemCallError readEntry(uint16_t number, std::vector<uint8_t> &into) override {
    return read(BootVariable::kEntry, number, into);
  }
  SystemCallError readOrder(std::vector<uint8_t> &into) override {
    return read(BootVariable::kOrder, 0, into);
  }
  SystemCallError writeEntry(uint16_t number, const std::vector<uint8_t> &from) override {
    return base::bootVariableWrite(base::systemHandle(), BootVariable::kEntry, number, from.data(),
                                   from.size());
  }
  SystemCallError writeOrder(const std::vector<uint8_t> &from) override {
    return base::bootVariableWrite(base::systemHandle(), BootVariable::kOrder, 0, from.data(),
                                   from.size());
  }

private:
  static SystemCallError read(BootVariable variable, uint16_t number, std::vector<uint8_t> &into) {
    into.resize(kMaxBootVariable);
    size_t size = 0;
    auto status = base::bootVariableRead(base::systemHandle(), variable, number, into.data(),
                                         into.size(), &size);
    into.resize((status == SystemCallError::kSuccess) ? size : 0);
    return status;
  }
};

// Both partitioning schemes are read, since both are used: UEFI machines boot from a GUID partition
// table, and the test media and many removable disks carry a master boot record. A GPT is
// identified by a protective MBR whose single entry covers the disk; any other MBR is read as an
// MBR. See kernel/boot.md. The record is kRecordSize bytes.
constexpr size_t kTableOffset = 446;
constexpr size_t kEntrySize = 16;
constexpr unsigned kEntryCount = 4;

// Within one entry, whose type is at kTypeOffset.
constexpr size_t kFirstBlockOffset = 8;
constexpr size_t kBlockCountOffset = 12;

// A slot with no type is unused, so a table with one partition does not describe three zero-block
// partitions.
constexpr uint8_t kTypeEmpty = 0x00;

// The GUID partition table is read and written by the rules in guidtable.h.

// The block sizes whose partition tables are read. Both tables count in the device's own blocks, so
// the MBR is the first 512 bytes of block 0, the GPT header begins block 1 and its array block 2;
// 512 and 4096 are the sizes disks are made with, NVMe namespaces formatted for 4 KB included.
constexpr uint32_t kSmallestBlock = 512;
constexpr uint32_t kLargestBlock = 4096;

// How much of the front of a disk holds its tables: an MBR, a GPT header and the whole entry array.
constexpr size_t frontBytes(uint32_t blockSize) {
  return (kGptHeaderBlock + 1) * blockSize + kGptMaxEntryCount * kGptMaxEntrySize;
}

// A buffer for the front of a disk at the largest block size, rounded up to pages, read at once
// rather than in three, since the array is checksummed as a whole; and after it, room for the
// backup copy at the disk's end, a header and an array.
constexpr size_t kBackOffset = 0x6000;
constexpr size_t kBufferSize = 0xc000;
static_assert(kBackOffset >= frontBytes(kLargestBlock),
              "the front of a disk has to fit in the buffer it is read into");
static_assert(kBufferSize - kBackOffset >= kLargestBlock + kGptMaxEntryCount * kGptMaxEntrySize,
              "the back of a disk has to fit in the buffer it is read into");

// How much of each end of a new partition is cleared, so that a file system whose blocks it was
// given is not found in it: what tells one is kept at the ends (services/desktopfs/desktopfs.h has
// a copy of its superblock at each), and partitions are placed by the megabyte.
constexpr uint64_t kClearedBytes = 1024 * 1024;

// A random GUID, version 4 in RFC 9562's terms, with the first three fields little-endian.
bool randomGuid(uint8_t into[16]) {
  if (getentropy(into, 16) != 0) {
    return false;
  }
  into[7] = static_cast<uint8_t>((into[7] & 0x0f) | 0x40);
  into[8] = static_cast<uint8_t>((into[8] & 0x3f) | 0x80);
  return true;
}

// One block device, held open for the life of the process: the volumes carved from it forward to
// it, so its client, which owns its channel, outlives discovery.
struct Disk {
  std::string name;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  bool readOnly = false;
  ::Medium medium = ::Medium::UNKNOWN;
  std::string model;
  bool discards = false;
  uint32_t maximumTransfer = 0;
  bool active = true;

  // What its table is, the blocks partitions can take, and a number no other table this has read
  // or written has.
  ::Scheme scheme = ::Scheme::UNKNOWN;
  Usable usable;
  uint64_t table = 0;

  // Its table is being replaced.
  bool changing = false;

  // It has one of Apple's partitions, so its table is left as it is.
  bool apple = false;
};

// One channel's access to a partition, which a claim revokes from every channel but its own. A
// window the driver serves (Block.openWindow) is revoked by closing it, through the disk's own
// connection, which opened it.
struct Access {
  bool revoked = false;
  uint32_t window = 0;
};

// One partition as one channel sees it, served as a Block.
//
// Every method forwards to the underlying disk with the partition's first block added. The bounds
// check matters: a holder of this effectively holds the disk's channel, and the offset is all that
// confines it to the partition.
//
// Each channel has a connection to the disk of its own rather than sharing the one discovery used,
// so the buffers the driver lends through it are this channel's alone: an id another channel's
// buffer has means nothing on this connection, and closing it returns them all.
class Volume : public rpc::Block::Service {
public:
  Volume(base::Executor &executor, Disk &disk, base::Channel connection, uint64_t first,
         uint64_t count, bool readOnly, std::shared_ptr<const Access> access)
      : disk_(disk), transport_(executor, std::move(connection), rpc::Block::kInterfaceId),
        block_(transport_), first_(first), count_(count), readOnly_(readOnly),
        access_(std::move(access)) {
    transport_.start();
  }

  // The channel ended: the disk connection goes now rather than when this is reaped, so the
  // driver releases the caller's buffers at once.
  void close() { transport_.close(); }

  base::rpc::Handled info(InfoContext context) override {
    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setBlockSize(disk_.blockSize);
    context.results().setBlockCount(count_);
    context.results().setReadOnly(readOnly_);
    context.results().setMedium(disk_.medium);
    context.results().setModel(disk_.model.c_str());
    context.results().setDiscards(disk_.discards && !readOnly_);
    context.results().setMaximumTransfer(disk_.maximumTransfer);
    context.reply();
    co_return;
  }

  base::rpc::Handled allocate(AllocateContext context) override {
    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto request = block_.allocateRequest();
    request.setSize(context.params().getSize());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setBuffer(answer.results().getBuffer());
    context.handles.pages = answer.handles.pages.take();
    context.reply();
    co_return;
  }

  base::rpc::Handled release(ReleaseContext context) override {
    auto request = block_.releaseRequest();
    request.setBuffer(context.params().getBuffer());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto segments = context.params().getSegments();

    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (!segments.size() || (segments.size() > kMostReadSegments)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // As far as the segments lie inside the partition: one past it ends the call there, as the
    // disk would end it at one past its own end.
    auto request = block_.readRequest();
    request.setBuffer(context.params().getBuffer());
    unsigned inside = 0;
    for (auto segment : segments) {
      if (!segment.getCount()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      if (!within(segment.getBlock(), segment.getCount())) {
        break;
      }
      ++inside;
    }
    if (!inside) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto forwarded = request.initSegments(inside);
    for (unsigned index = 0; index < inside; ++index) {
      forwarded[index].setBlock(first_ + segments[index].getBlock());
      forwarded[index].setCount(segments[index].getCount());
      forwarded[index].setOffset(segments[index].getOffset());
    }
    auto answer = co_await request.send();
    if (!usable()) {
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
    auto block = context.params().getBlock();
    auto count = context.params().getCount();

    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (readOnly_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    if (!within(block, count)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto request = block_.writeRequest();
    request.setBlock(first_ + block);
    request.setCount(count);
    request.setBuffer(context.params().getBuffer());
    request.setOffset(context.params().getOffset());
    auto answer = co_await request.send();
    if (!usable()) {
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
    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto answer = co_await block_.flushRequest().send();
    if (!usable()) {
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

  base::rpc::Handled discard(DiscardContext context) override {
    auto ranges = context.params().getRanges();

    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    // Refused here as the disk would, so the answer does not depend on the ranges.
    if (!disk_.discards || readOnly_) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    if (!ranges.size() || (ranges.size() > kMostDiscardRanges)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto request = block_.discardRequest();
    auto forwarded = request.initRanges(ranges.size());
    for (unsigned index = 0; index < ranges.size(); ++index) {
      auto block = ranges[index].getBlock();
      auto count = ranges[index].getCount();
      if (!count) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      if (!within(block, count)) {
        context.fail(SystemCallError::kOutOfBounds);
        co_return;
      }
      forwarded[index].setBlock(first_ + block);
      forwarded[index].setCount(count);
    }

    auto answer = co_await request.send();
    if (!usable()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setDiscarded(answer.results().getDiscarded());
    context.reply();
    co_return;
  }

private:
  bool usable() const { return disk_.active && !access_->revoked; }

  // Subtraction rather than `block + count <= count_`, since that sum could overflow and make a
  // request past the end appear to fit.
  bool within(uint64_t block, uint64_t count) const {
    return (block <= count_) && (count <= count_ - block);
  }

  Disk &disk_;
  base::rpc::Client transport_;
  rpc::Block::Client block_;
  uint64_t first_;
  uint64_t count_;
  bool readOnly_;
  std::shared_ptr<const Access> access_;
};

class Registry : public rpc::VolumeRegistry::Service {
public:
  Registry(base::Executor &executor, base::Channel registry)
      : executor_(executor),
        registryTransport_(executor, std::move(registry), rpc::ServiceRegistry::kInterfaceId),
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

    devicesTransport_ = std::make_unique<base::rpc::Client>(
        executor_, opened.handles.service.take(), rpc::DeviceRegistry::kInterfaceId);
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
      if (volume.listed()) {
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

    // Not logged: a file system is asked about every source, including ones that are not volumes,
    // and answers by trying to open it, so unknown names are normal.
    auto *named = find(wanted);
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Channels whose volume has been reaped hold their access nowhere else.
    std::erase_if(named->opened, [](const auto &access) { return access.use_count() == 1; });

    // Listed before the disk is opened, so a claim meanwhile revokes this channel too. What the
    // channel needs is copied out first, since volumes_ can grow while this waits.
    auto access = std::make_shared<Access>();
    named->opened.push_back(access);
    auto &disk = *named->disk;
    auto place = named->place;

    // A window the driver serves, so the holder's transfers go to the driver directly rather than
    // through this service. Kept here only so a claim can close it.
    auto window = disk.block->openWindowRequest();
    window.setBlock(place.first);
    window.setCount(place.count);
    window.setReadOnly(isReadOnly(disk, place));
    auto opened = co_await window.send();
    if (opened.ok()) {
      access->window = opened.results().getWindow();
      if (access->revoked || !disk.active) {
        // Claimed or withdrawn while this waited.
        auto close = disk.block->closeWindowRequest();
        close.setWindow(access->window);
        (void)co_await close.send();
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      context.handles.volume = std::move(opened.handles.channel);
      context.reply();
      co_return;
    }

    // A driver without windows is forwarded to, as a claim is.
    auto connection = co_await connect(disk);
    if (!connection.valid()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.handles.volume =
        base::Channel(serve(disk, std::move(connection), place, std::move(access), nullptr));
    context.reply();
    co_return;
  }

  base::rpc::Handled describe(DescribeContext context) override {
    auto *named = find(context.params().getName().cStr());
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto into = context.results().initDescription();
    into.setMedium(named->disk->medium);
    into.setModel(named->disk->model.c_str());
    into.setDisk(named->disk->name.c_str());
    into.setScheme(named->place.scheme);
    into.setFirstBlock(named->place.first);
    into.setBlockCount(named->place.count);
    into.setBlockSize(named->disk->blockSize);
    into.setMbrType(named->place.mbrType);
    into.setTypeGuid(named->place.typeGuid.c_str());
    into.setUniqueGuid(named->place.uniqueGuid.c_str());
    into.setName(named->place.name.c_str());
    into.setReadOnly(isReadOnly(*named->disk, named->place));
    context.reply();
    co_return;
  }

  base::rpc::Handled claim(ClaimContext context) override {
    auto *named = find(context.params().getName().cStr());
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (isAppleType(named->place.typeGuid)) {
      desktop::base::logWarning("%s is one of Apple's partitions, and may not be claimed.",
                                named->name.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // Every channel opened so far fails from here on, so whatever was using the partition cannot
    // write to it behind the holder, and the partition leaves the membership so the VFS withdraws
    // its mount. A window's driver is told to close it, which it does before the claim's channel
    // is handed out below.
    std::vector<uint32_t> windows;
    revoke(*named, windows);
    auto claimed = std::make_shared<Access>();
    named->claimed = claimed;
    membershipChanged();
    desktop::base::logInfo("%s was claimed.", named->name.c_str());

    // Copied out before waiting, as in open().
    auto &disk = *named->disk;
    auto place = named->place;
    (void)co_await closeWindows(disk, std::move(windows));

    auto connection = co_await connect(disk);
    if (!connection.valid()) {
      // Returned at once, as the end of the claim's channel would return it.
      Served unserved;
      unserved.registry = this;
      unserved.claimed = std::move(claimed);
      channelEnded(&unserved);
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.handles.volume =
        base::Channel(serve(disk, std::move(connection), place, claimed, claimed));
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
      if (volume.listed()) {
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

  base::rpc::Handled disks(DisksContext context) override {
    std::vector<const Disk *> active;
    for (const auto &disk : disks_) {
      if (disk->active) {
        active.push_back(disk.get());
      }
    }

    auto into = context.results().initDisks(static_cast<unsigned>(active.size()));
    for (unsigned index = 0; index < active.size(); ++index) {
      const auto &disk = *active[index];
      into[index].setName(disk.name.c_str());
      into[index].setMedium(disk.medium);
      into[index].setModel(disk.model.c_str());
      into[index].setBlockSize(disk.blockSize);
      into[index].setBlockCount(disk.blockCount);
      into[index].setReadOnly(disk.readOnly);
      into[index].setScheme(disk.scheme);
      into[index].setFirstUsable(disk.usable.first);
      into[index].setEndUsable(disk.usable.end);
      into[index].setTable(disk.table);
      into[index].setApple(disk.apple);
    }
    context.reply();
    co_return;
  }

  // Never one to write through, so not kept to be revoked: reading what a disk holds while its
  // partitions are claimed or change harms nothing.
  base::rpc::Handled openDisk(OpenDiskContext context) override {
    auto *disk = findDisk(context.params().getDisk().cStr());
    if (!disk) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto window = disk->block->openWindowRequest();
    window.setBlock(0);
    window.setCount(disk->blockCount);
    window.setReadOnly(true);
    auto opened = co_await window.send();
    if (!opened.ok()) {
      context.fail(opened.status());
      co_return;
    }
    context.handles.disk = std::move(opened.handles.channel);
    context.reply();
    co_return;
  }

  // Asked only through CallerRegistry, which says whether the caller may.
  base::rpc::Handled layOut(LayOutContext context) override {
    auto params = context.params();
    auto *found = findDisk(params.getDisk().cStr());
    if (!found) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto &disk = *found;
    if (disk.readOnly) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    if (disk.apple) {
      refuse(disk, "it has Apple's partitions");
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (disk.changing) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    if (params.getTable() != disk.table) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    Layout layout;
    layout.fresh = params.getFresh();
    for (auto entry : params.getPartitions()) {
      TableEntry wanted;
      std::string_view unique = entry.getUniqueGuid().cStr();
      auto isNew = unique.empty();
      if (!parseGuid(entry.getTypeGuid().cStr(), wanted.type) ||
          (isNew ? !randomGuid(wanted.unique) : !parseGuid(unique, wanted.unique)) ||
          (layout.fresh && !isNew)) {
        refuse(disk, "a partition's GUID is not one it can have");
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      wanted.first = entry.getFirstBlock();
      wanted.count = entry.getBlockCount();
      wanted.name = entry.getName().cStr();
      layout.partitions.push_back(std::move(wanted));
      layout.isNew.push_back(isNew);
    }

    disk.changing = true;
    auto status = co_await changeTable(disk, std::move(layout));
    disk.changing = false;
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // This and addBootEntry are asked only through CallerRegistry, as layOut is. They wait for the
  // firmware with everything else here, which its calls stop every processor for anyway.
  base::rpc::Handled bootEntries(BootEntriesContext context) override {
    FirmwareVariables variables;
    std::vector<NumberedEntry> found;
    auto status = listBootEntries(variables, found);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto into = context.results().initEntries(static_cast<unsigned>(found.size()));
    for (unsigned index = 0; index < found.size(); ++index) {
      const auto &entry = found[index].entry;
      into[index].setNumber(found[index].number);
      into[index].setDescription(entry.description.c_str());
      into[index].setActive(entry.active);
      if (entry.hasLoader) {
        into[index].setPartition(guidText(entry.loader.unique).c_str());
        into[index].setPath(entry.loader.path.c_str());
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled addBootEntry(AddBootEntryContext context) override {
    auto params = context.params();
    const auto *named = find(params.getPartition().cStr());
    if (!named) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    NewBootEntry wanted;
    const auto &place = named->place;
    std::string_view path = params.getPath().cStr();
    if ((place.scheme != ::Scheme::GPT) || !parseGuid(place.uniqueGuid, wanted.loader.unique) ||
        !path.starts_with('\\')) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    wanted.description = params.getDescription().cStr();
    wanted.loader.path = path;
    wanted.partition = place.number;
    wanted.first = place.first;
    wanted.count = place.count;

    FirmwareVariables variables;
    uint16_t number = 0;
    auto added = false;
    auto status = volumes::addBootEntry(variables, wanted, number, added);
    if (status != SystemCallError::kSuccess) {
      desktop::base::logWarning("Adding a boot entry for %s on %s failed with %ld.",
                                wanted.loader.path.c_str(), named->name.c_str(),
                                static_cast<long>(status));
      context.fail(status);
      co_return;
    }
    if (added) {
      desktop::base::logInfo("The firmware now starts %s on %s first, as Boot%04X.",
                             wanted.loader.path.c_str(), named->name.c_str(), number);
    }
    context.results().setNumber(number);
    context.results().setAdded(added);
    context.reply();
    co_return;
  }

private:
  // What a disk's table is to hold, and which of its partitions are not in it yet. `fresh` is for a
  // new table, in which all of them are.
  struct Layout {
    std::vector<TableEntry> partitions;
    std::vector<bool> isNew;
    bool fresh = false;
  };

  // Where a partition is, as its table describes it.
  struct Place {
    ::Scheme scheme = ::Scheme::MBR;
    uint64_t first = 0;
    uint64_t count = 0;
    uint8_t mbrType = 0;

    // Its place in a GPT's array, from 1, which is the number another system knows it by.
    uint32_t number = 0;
    std::string typeGuid;
    std::string uniqueGuid;
    std::string name;
  };

  struct Named {
    std::string name;
    Place place;
    Disk *disk = nullptr;
    bool active = true;

    // Every channel open on it, to revoke when it is claimed, and the claim's own while held.
    std::vector<std::shared_ptr<Access>> opened;
    std::shared_ptr<Access> claimed;

    bool listed() const { return active && !claimed; }
  };

  // A partition that can be opened, described or claimed by its name. Good only until the handler
  // waits: volumes_ grows as disks are found and partitions made.
  Named *find(const std::string &wanted) {
    for (auto &candidate : volumes_) {
      if (candidate.listed() && (candidate.name == wanted)) {
        return &candidate;
      }
    }
    return nullptr;
  }

  // A disk that has not gone, by its name. Kept for the life of the process, withdrawn or not.
  Disk *findDisk(std::string_view wanted) {
    for (auto &disk : disks_) {
      if (disk->active && (disk->name == wanted)) {
        return disk.get();
      }
    }
    return nullptr;
  }

  // A connection to the disk of a channel's own; see Volume. Invalid if the disk has gone or would
  // not open.
  base::Async<base::Channel> connect(Disk &disk) {
    if (!disk.active) {
      co_return base::Channel();
    }

    auto request = devices_->openRequest();
    request.setName(disk.name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("Opening %s for a volume failed with %ld.", disk.name.c_str(),
                              static_cast<long>(opened.status()));
      co_return base::Channel();
    }

    co_return opened.handles.device.take();
  }

  // Has every channel open on a partition fail from here on. `windows` receives those its driver
  // serves, which closeWindows() ends.
  static void revoke(Named &named, std::vector<uint32_t> &windows) {
    for (auto &access : named.opened) {
      access->revoked = true;
      if (access->window) {
        windows.push_back(access->window);
      }
    }
    named.opened.clear();
  }

  // Through the connection that opened them, unless the disk has gone, and they with it.
  base::Async<bool> closeWindows(Disk &disk, std::vector<uint32_t> windows) {
    for (auto window : windows) {
      if (!disk.active) {
        co_return false;
      }
      auto close = disk.block->closeWindowRequest();
      close.setWindow(window);
      (void)co_await close.send();
    }
    co_return true;
  }

  // One channel per caller, answered here rather than passed on. Unlike the Device Manager, which
  // tells a driver about a caller, the partition layer replies itself. `claimed` is set for a
  // claim, whose end returns the partition.
  ChannelHandle serve(Disk &disk, base::Channel connection, const Place &place,
                      std::shared_ptr<Access> access, std::shared_ptr<Access> claimed) {
    // Channels whose callers have gone, swept when another opens. A finished server can still have
    // a call forwarded to the disk and using its volume, so it waits for those too.
    std::erase_if(channels_, [](const auto &channel) {
      return channel->server->finished() && channel->server->idle();
    });

    auto pair = base::Channel::create();
    auto channel = std::make_unique<Served>();
    channel->registry = this;
    channel->volume =
        std::make_unique<Volume>(executor_, disk, std::move(connection), place.first, place.count,
                                 isReadOnly(disk, place), std::move(access));
    channel->server =
        std::make_unique<rpc::Block::Server>(executor_, std::move(pair.second), *channel->volume);
    channel->claimed = std::move(claimed);
    channel->server->onEnded(&Registry::channelEnded, channel.get());
    channel->server->start();
    channels_.push_back(std::move(channel));
    return pair.first.release();
  }

  // One served channel, owned by its server. The server is declared after the volume it serves so
  // it is destroyed first.
  struct Served {
    Registry *registry = nullptr;
    std::unique_ptr<Volume> volume;
    std::unique_ptr<rpc::Block::Server> server;
    std::shared_ptr<Access> claimed;
  };

  // A channel closed. Its disk connection closes with it, which returns its buffers to the driver.
  //
  // A claim's channel also returns the partition, under a new name, so a watcher that never saw it
  // leave still sees a partition it has not probed.
  static void channelEnded(void *state) {
    auto &channel = *static_cast<Served *>(state);
    if (channel.volume) {
      channel.volume->close();
    }

    if (!channel.claimed) {
      return;
    }

    auto &registry = *channel.registry;
    channel.claimed->revoked = true;
    for (auto &named : registry.volumes_) {
      if (named.claimed == channel.claimed) {
        named.claimed.reset();
        auto previous = named.name;
        named.name = registry.nextName();
        desktop::base::logInfo("%s was released and is now %s.", previous.c_str(),
                               named.name.c_str());
        registry.membershipChanged();
      }
    }
  }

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
    disk->transport = std::make_unique<base::rpc::Client>(executor_, device.handles.device.take(),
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
    disk->model = described.results().getModel().cStr();
    disk->discards = described.results().getDiscards();
    disk->maximumTransfer = described.results().getMaximumTransfer();

    disk->table = nextTable_++;
    auto blockSize = disk->blockSize;
    if ((blockSize >= kSmallestBlock) && (blockSize <= kLargestBlock) &&
        !(blockSize & (blockSize - 1))) {
      // A buffer the driver lends, as every Block transfer goes through; returned once read.
      auto allocation = disk->block->allocateRequest();
      allocation.setSize(kBufferSize);
      auto allocated = co_await allocation.send();
      if (!allocated.ok()) {
        desktop::base::logError("%s would not lend a buffer to read its front: %ld.", name.c_str(),
                                static_cast<long>(allocated.status()));
        co_return false;
      }

      auto buffer = allocated.results().getBuffer();
      base::Pageset pages = allocated.handles.pages.take();
      auto vmar = base::Vmar::reserve(kCurrentAddressSpace, kBufferSize);
      auto *record =
          reinterpret_cast<uint8_t *>(vmar.map(pages, kBufferSize, MemoryPermissions::kReadWrite,
                                               MemoryCache::kWriteBack, 0, vmar.start()));

      // The start of the disk rather than its first block, since a GPT is a header and an array
      // after the MBR, and the array is checksummed as a whole. A shorter disk is read as far as it
      // goes.
      auto wanted = (frontBytes(blockSize) + blockSize - 1) / blockSize;
      auto blocks = static_cast<uint32_t>(std::min<uint64_t>(wanted, disk->blockCount));
      auto readRequest = disk->block->readRequest();
      readRequest.setBuffer(buffer);
      auto front = readRequest.initSegments(1)[0];
      front.setBlock(0);
      front.setCount(blocks);
      front.setOffset(0);

      auto answer = co_await readRequest.send();
      if (!answer.ok() || (answer.results().getTransferred() != blocks)) {
        desktop::base::logError("Reading the front of %s failed with %ld.", name.c_str(),
                                static_cast<long>(answer.status()));
        co_return false;
      }

      if (isProtective(record)) {
        (void)co_await mendGuidTable(*disk, buffer, record, blocks);
      }
      disk->usable = usable(blockSize, disk->blockCount);
      cut(*disk, record, blocks);

      auto release = disk->block->releaseRequest();
      release.setBuffer(buffer);
      (void)co_await release.send();
    } else {
      desktop::base::logInfo("%s is %u bytes to a block, whose partition tables are not read.",
                             name.c_str(), blockSize);
    }

    disks_.push_back(std::move(disk));
    co_return true;
  }

  // Moves `count` blocks at `block` between the disk and the buffer at `offset`, all of them or
  // false. `disk` is the connection that lent the buffer.
  base::Async<bool> transfer(rpc::Block::Client &disk, bool writing, uint32_t buffer, size_t offset,
                             uint64_t block, uint32_t count) {
    uint32_t transferred = 0;
    auto ok = false;
    if (writing) {
      auto request = disk.writeRequest();
      request.setBlock(block);
      request.setCount(count);
      request.setBuffer(buffer);
      request.setOffset(offset);
      auto answer = co_await request.send();
      ok = answer.ok();
      transferred = ok ? answer.results().getTransferred() : 0;
    } else {
      auto request = disk.readRequest();
      request.setBuffer(buffer);
      auto segment = request.initSegments(1)[0];
      segment.setBlock(block);
      segment.setCount(count);
      segment.setOffset(offset);
      auto answer = co_await request.send();
      ok = answer.ok();
      transferred = ok ? answer.results().getTransferred() : 0;
    }
    co_return ok && (transferred == count);
  }

  // Writes `count` blocks at `block` from the buffer at `offset` and waits for the device to have
  // them.
  base::Async<bool> writeThrough(rpc::Block::Client &disk, uint32_t buffer, size_t offset,
                                 uint64_t block, uint32_t count) {
    co_return co_await transfer(disk, true, buffer, offset, block, count) &&
        (co_await disk.flushRequest().send()).ok();
  }

  // Writes both copies of a table, the backup first, behind a barrier, so a stop before the primary
  // is whole leaves a backup that mendGuidTable() reads. The front is at the buffer's start.
  base::Async<bool> writeTable(rpc::Block::Client &disk, uint32_t buffer, uint64_t diskBlocks,
                               uint32_t arrayBlocks) {
    co_return co_await writeThrough(disk, buffer, kBackOffset, diskBlocks - 1 - arrayBlocks,
                                    arrayBlocks + 1) &&
        co_await writeThrough(disk, buffer, 0, 0,
                              static_cast<uint32_t>(kGptHeaderBlock + 1) + arrayBlocks);
  }

  // Clears the blocks from `first` to `end`, through a buffer of zeroes.
  base::Async<bool> clear(rpc::Block::Client &disk, uint32_t buffer, uint32_t blockSize,
                          uint64_t first, uint64_t end) {
    while (first < end) {
      auto count = static_cast<uint32_t>(std::min<uint64_t>(end - first, kBufferSize / blockSize));
      if (!co_await transfer(disk, true, buffer, 0, first, count)) {
        co_return false;
      }
      first += count;
    }
    co_return true;
  }

  static void refuse(const Disk &disk, const char *reason) {
    desktop::base::logWarning("%s's partition table was not changed: %s.", disk.name.c_str(),
                              reason);
  }

  // A buffer the driver lends, mapped here, of kBufferSize. Returned when its connection ends.
  struct Lent {
    uint32_t id = 0;
    base::Pageset pages;
    base::Vmar vmar;
    uint8_t *bytes = nullptr;
  };

  base::Async<std::unique_ptr<Lent>> borrow(rpc::Block::Client &disk) {
    auto request = disk.allocateRequest();
    request.setSize(kBufferSize);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return nullptr;
    }
    auto lent = std::make_unique<Lent>();
    lent->id = answer.results().getBuffer();
    lent->pages = answer.handles.pages.take();
    lent->vmar = base::Vmar::reserve(kCurrentAddressSpace, kBufferSize);
    lent->bytes = reinterpret_cast<uint8_t *>(
        lent->vmar.map(lent->pages, kBufferSize, MemoryPermissions::kReadWrite,
                       MemoryCache::kWriteBack, 0, lent->vmar.start()));
    co_return lent;
  }

  // Gives a disk the table `layout` describes; see VolumeRegistry.layOut. The disk's table is read
  // again rather than kept, and everything is checked before anything changes.
  //
  // The partitions that go stop being served first, so nothing writes to blocks the new table gives
  // to another. The new ones are cleared before the table names them, so none is ever found to hold
  // what its blocks held before.
  base::Async<SystemCallError> changeTable(Disk &disk, Layout layout) {
    // A connection of its own, which outlasts the disk's being withdrawn while this waits.
    auto connection = co_await connect(disk);
    if (!connection.valid()) {
      co_return SystemCallError::kCanceled;
    }
    base::rpc::Client transport(executor_, std::move(connection), rpc::Block::kInterfaceId);
    rpc::Block::Client block(transport);
    transport.start();

    auto blockSize = disk.blockSize;
    auto diskBlocks = disk.blockCount;
    if (!disk.usable.end) {
      refuse(disk,
             "it is too small for one, or its blocks are of a size whose tables are not read");
      co_return SystemCallError::kInvalid;
    }
    auto table = co_await borrow(block);
    auto zeroes = co_await borrow(block);
    auto blocks = static_cast<uint32_t>((frontBytes(blockSize) + blockSize - 1) / blockSize);
    if (!table || !zeroes || !co_await transfer(block, false, table->id, 0, 0, blocks)) {
      desktop::base::logError("Reading %s's partition table failed.", disk.name.c_str());
      co_return SystemCallError::kUnexpected;
    }
    memset(zeroes->bytes, 0, kBufferSize);

    // What the table holds and this does not list would go unseen, and one of Apple's partitions
    // may be in a table that has changed, or did not check, since the disk was first read.
    ArrayShape was;
    auto *current = table->bytes + kGptHeaderBlock * blockSize;
    if (checkHeader(current, blockSize, diskBlocks, kGptHeaderBlock, was)) {
      auto entries = readEntries(table->bytes + was.block * blockSize, was);
      if (hasApple(entries)) {
        refuse(disk, "it has Apple's partitions");
        co_return SystemCallError::kAccessDenied;
      }
      if (!layout.fresh && (disk.scheme == ::Scheme::GPT)) {
        for (const auto &entry : entries) {
          if (!holds(disk, guidText(entry.unique))) {
            refuse(disk, "it has a partition that lies outside the disk");
            co_return SystemCallError::kInvalid;
          }
        }
      }
    }

    uint8_t identity[16];
    if (layout.fresh && !randomGuid(identity)) {
      co_return SystemCallError::kUnexpected;
    }
    uint64_t arrayBlocks = 0;
    auto problem =
        volumes::layOut(table->bytes, table->bytes + kBackOffset, blockSize, diskBlocks,
                        layout.partitions, layout.fresh ? identity : nullptr, arrayBlocks);
    if (problem != LayoutProblem::kNone) {
      refuse(disk, problemText(problem));
      co_return SystemCallError::kInvalid;
    }

    // A partition named by a GUID no partition has would otherwise be made without being cleared.
    std::vector<std::string> kept;
    for (size_t index = 0; index < layout.partitions.size(); ++index) {
      if (!layout.isNew[index]) {
        kept.push_back(guidText(layout.partitions[index].unique));
        if (!holds(disk, kept.back())) {
          refuse(disk, "it has no partition with a GUID that was named");
          co_return SystemCallError::kInvalid;
        }
      }
    }
    auto goes = [&](const Named &named) {
      return named.active && (named.disk == &disk) &&
             (std::find(kept.begin(), kept.end(), named.place.uniqueGuid) == kept.end());
    };
    if (std::any_of(volumes_.begin(), volumes_.end(),
                    [&](const Named &named) { return goes(named) && named.claimed; })) {
      refuse(disk, "a partition that would go is claimed");
      co_return SystemCallError::kBusy;
    }
    if (!disk.active) {
      co_return SystemCallError::kCanceled;
    }

    // From here the disk changes. volumes_ can grow while this waits, so the partitions that go are
    // kept by their places in it, which do not change.
    std::vector<size_t> gone;
    std::vector<uint32_t> windows;
    for (size_t index = 0; index < volumes_.size(); ++index) {
      if (goes(volumes_[index])) {
        volumes_[index].active = false;
        revoke(volumes_[index], windows);
        gone.push_back(index);
      }
    }
    if (!gone.empty()) {
      membershipChanged();
    }
    auto changed = co_await closeWindows(disk, std::move(windows));

    auto ends = std::max<uint64_t>(kClearedBytes / blockSize, 1);
    for (size_t index = 0; changed && (index < layout.partitions.size()); ++index) {
      if (layout.isNew[index]) {
        auto first = layout.partitions[index].first;
        auto end = first + layout.partitions[index].count;
        auto front = std::min(end, first + ends);
        changed = co_await clear(block, zeroes->id, blockSize, first, front) &&
                  co_await clear(block, zeroes->id, blockSize, std::max(front, end - ends), end);
      }
    }
    changed = changed &&
              co_await writeTable(block, table->id, diskBlocks, static_cast<uint32_t>(arrayBlocks));
    if (!disk.active) {
      co_return SystemCallError::kCanceled;
    }
    if (!changed) {
      // Those that were to go are still in the table, as far as can be told.
      desktop::base::logError("Writing %s's partition table failed.", disk.name.c_str());
      for (auto index : gone) {
        volumes_[index].active = true;
        volumes_[index].name = nextName();
      }
      membershipChanged();
      co_return SystemCallError::kUnexpected;
    }

    ArrayShape shape;
    auto *header = table->bytes + kGptHeaderBlock * blockSize;
    (void)checkHeader(header, blockSize, diskBlocks, kGptHeaderBlock, shape);
    disk.scheme = ::Scheme::GPT;
    disk.usable = usable(header, shape, blockSize, diskBlocks);
    disk.table = nextTable_++;
    desktop::base::logInfo("%s was given a partition table of %u partition(s).", disk.name.c_str(),
                           static_cast<unsigned>(layout.partitions.size()));
    for (const auto &entry : readEntries(table->bytes + shape.block * blockSize, shape)) {
      for (auto &partition : layout.partitions) {
        if (!memcmp(partition.unique, entry.unique, sizeof(entry.unique))) {
          partition.index = entry.index;
        }
      }
    }
    for (size_t index = 0; index < layout.partitions.size(); ++index) {
      auto place = placeOf(layout.partitions[index]);
      if (layout.isNew[index]) {
        take(disk, std::move(place), "new partition", static_cast<unsigned>(index));
        continue;
      }
      for (auto &named : volumes_) {
        if (named.active && (named.disk == &disk) && (named.place.uniqueGuid == place.uniqueGuid)) {
          named.place = place;
        }
      }
    }
    membershipChanged();
    co_return SystemCallError::kSuccess;
  }

  // Whether a disk has a partition of this unique GUID, claimed or not.
  bool holds(const Disk &disk, const std::string &unique) const {
    return std::any_of(volumes_.begin(), volumes_.end(), [&](const Named &named) {
      return named.active && (named.disk == &disk) && (named.place.uniqueGuid == unique);
    });
  }

  // Whether a partition is only ever read.
  static bool isReadOnly(const Disk &disk, const Place &place) {
    return disk.readOnly || isAppleType(place.typeGuid);
  }

  static bool hasApple(const std::vector<TableEntry> &entries) {
    return std::any_of(entries.begin(), entries.end(),
                       [](const TableEntry &entry) { return isAppleType(guidText(entry.type)); });
  }

  static Place placeOf(const TableEntry &entry) {
    Place place;
    place.scheme = ::Scheme::GPT;
    place.first = entry.first;
    place.count = entry.count;
    place.number = entry.index + 1;
    place.typeGuid = guidText(entry.type);
    place.uniqueGuid = guidText(entry.unique);
    place.name = entry.name;
    return place;
  }

  // Before a GPT disk is carved, as far as the device allows writing: a primary table that does not
  // check is made again from the backup at the disk's end, which UEFI firmware also reads, and a
  // first-boot image's last partition takes the rest of the disk it was written to
  // (services/storage.md#a-first-boot). `front` is the first `blocks` blocks, read into the start
  // of the lent `buffer`, which it changes to what it writes; its back half is room for the backup.
  base::Async<bool> mendGuidTable(Disk &disk, uint32_t buffer, uint8_t *front, uint32_t blocks) {
    auto blockSize = disk.blockSize;
    auto *back = front + kBackOffset;
    auto *header = front + kGptHeaderBlock * blockSize;
    ArrayShape shape;
    auto primary = checkHeader(header, blockSize, disk.blockCount, kGptHeaderBlock, shape) &&
                   (shape.block + shape.blocks(blockSize) <= blocks) &&
                   checkArray(header, front + shape.block * blockSize, shape);
    if (!primary) {
      // A header that checks, of a layout this does not read, is another tool's: cut() says so.
      ArrayShape layout;
      if (headerChecks(header, blockSize) &&
          !checkHeader(header, blockSize, disk.blockCount, kGptHeaderBlock, layout)) {
        co_return false;
      }

      // The backup header in the disk's last block, and the array it names after it in the buffer.
      ArrayShape backup;
      if (!co_await transfer(*disk.block, false, buffer, kBackOffset, disk.blockCount - 1, 1) ||
          !checkHeader(back, blockSize, disk.blockCount, disk.blockCount - 1, backup) ||
          (kGptHeaderBlock + 1 + backup.blocks(blockSize) > blocks) ||
          !co_await transfer(*disk.block, false, buffer, kBackOffset + blockSize, backup.block,
                             static_cast<uint32_t>(backup.blocks(blockSize))) ||
          !checkArray(back, back + blockSize, backup)) {
        co_return false;
      }

      // A Mac's own disk is read by that copy, and left for macOS to mend.
      auto apple = hasApple(readEntries(back + blockSize, backup));
      restoreFront(front, back, back + blockSize, backup, blockSize, disk.blockCount);
      desktop::base::logWarning("%s's partition table did not check, and was %s from the copy at "
                                "the disk's end.",
                                disk.name.c_str(), apple ? "read" : "made again");
      if (!disk.readOnly && !apple &&
          !co_await writeThrough(*disk.block, buffer, kGptHeaderBlock * blockSize, kGptHeaderBlock,
                                 static_cast<uint32_t>(1 + backup.blocks(blockSize)))) {
        desktop::base::logError("Writing %s's partition table again failed.", disk.name.c_str());
      }
      shape = backup;
      shape.block = kGptHeaderBlock + 1;
    }

    // Not a RAM disk, which is gone when the machine stops, and whose length is the image's.
    if (disk.readOnly || (disk.medium == ::Medium::MEMORY) ||
        hasApple(readEntries(front + shape.block * blockSize, shape))) {
      co_return true;
    }

    uint8_t fresh[16];
    if (!randomGuid(fresh)) {
      co_return false;
    }

    auto arrayBlocks = static_cast<uint32_t>(shape.blocks(blockSize));
    std::vector<uint8_t> was(front, front + (kGptHeaderBlock + 1 + arrayBlocks) * blockSize);
    if (!takeDisk(front, back, blockSize, disk.blockCount, fresh)) {
      co_return true;
    }

    // Should either copy fail, the disk is carved as it was, which every table it may now hold
    // agrees with as far as the old partition goes.
    if (!co_await writeTable(*disk.block, buffer, disk.blockCount, arrayBlocks)) {
      desktop::base::logError("Writing %s's partition table failed, so its last partition keeps "
                              "its length.",
                              disk.name.c_str());
      memcpy(front, was.data(), was.size());
      co_return false;
    }

    desktop::base::logInfo("%s holds a first-boot image, whose last partition now reaches the end "
                           "of the disk.",
                           disk.name.c_str());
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
    if (changed) {
      membershipChanged();
    }
    desktop::base::logInfo("Withdrew the volumes on %s.", disk.name.c_str());
  }

  std::string nextName() { return "volume/" + std::to_string(nextVolumeIndex_++); }

  void membershipChanged() {
    ++generation_;
    volumeWaiters_.clear();
  }

  // Adds one volume after checking its bounds against the disk. `where` says which table and slot
  // it came from, for the log line recording how the disk was read.
  void take(Disk &disk, Place place, const char *where, unsigned index) {
    auto first = place.first;
    auto count = place.count;
    // A partition table is disk-supplied data, so it is checked rather than trusted. An entry
    // extending past the device would otherwise become a volume whose bounds check accepts blocks
    // the device lacks.
    if (!count || (first >= disk.blockCount) || (count > disk.blockCount - first)) {
      desktop::base::logWarning("%s %s %u lies outside the disk and is ignored.", disk.name.c_str(),
                                where, index);
      return;
    }

    auto apple = isAppleType(place.typeGuid);
    disk.apple = disk.apple || apple;

    auto name = nextName();
    desktop::base::logInfo("%s is %s %s %u: %llu blocks at %llu%s.", name.c_str(),
                           disk.name.c_str(), where, index, static_cast<unsigned long long>(count),
                           static_cast<unsigned long long>(first),
                           apple ? ", Apple's, only to read" : "");

    volumes_.push_back({std::move(name), std::move(place), &disk, true, {}, {}});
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
    if (memcmp(header, kGptSignature, kGptSignatureSize) != 0) {
      desktop::base::logWarning("%s has a protective MBR but no GUID partition table.",
                                disk.name.c_str());
      return;
    }

    // A header that fails its checksum is not used, since the device may be wrong about it.
    ArrayShape shape;
    if (!checkHeader(header, disk.blockSize, disk.blockCount, kGptHeaderBlock, shape)) {
      desktop::base::logWarning("%s has a partition table header that does not check, or of a "
                                "layout this does not read.",
                                disk.name.c_str());
      return;
    }

    if ((shape.block + shape.blocks(disk.blockSize)) > blocks) {
      desktop::base::logWarning("%s is too short for its partition table.", disk.name.c_str());
      return;
    }

    const auto *entries = front + shape.block * blockSize;
    if (!checkArray(header, entries, shape)) {
      desktop::base::logWarning("%s has a partition table with a bad checksum.", disk.name.c_str());
      return;
    }

    disk.scheme = ::Scheme::GPT;
    disk.usable = usable(header, shape, disk.blockSize, disk.blockCount);
    for (const auto &entry : readEntries(entries, shape)) {
      take(disk, placeOf(entry), "partition", entry.index);
    }
  }

  // Carves the start of one disk into volumes. An MBR without a signature is an unpartitioned disk,
  // which is normal (blank or unformatted media), so it is logged at debug rather than as an error.
  void cut(Disk &disk, const uint8_t *front, uint32_t blocks) {
    if ((front[kSignatureOffset] != 0x55) || (front[kSignatureOffset + 1] != 0xaa)) {
      desktop::base::logDebug("%s has no partition table.", disk.name.c_str());
      disk.scheme = ::Scheme::NONE;
      return;
    }

    // Unknown unless the table turns out to be one this reads.
    if (isProtective(front)) {
      cutGuidTable(disk, front, blocks);
      return;
    }

    disk.scheme = ::Scheme::MBR;

    for (unsigned index = 0; index < kEntryCount; ++index) {
      const auto *entry = front + kTableOffset + index * kEntrySize;
      if (entry[kTypeOffset] == kTypeEmpty) {
        continue;
      }

      desktop::base::logDebug("%s record entry %u is of type %02x.", disk.name.c_str(), index,
                              entry[kTypeOffset]);
      Place place;
      place.first = readLittle(entry + kFirstBlockOffset);
      place.count = readLittle(entry + kBlockCountOffset);
      place.mbrType = entry[kTypeOffset];
      take(disk, std::move(place), "record entry", index);
    }
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> devicesTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> devices_;
  std::vector<std::unique_ptr<Disk>> disks_;
  std::vector<Named> volumes_;
  std::vector<std::unique_ptr<Served>> channels_;
  std::vector<base::Channel> volumeWaiters_;
  uint64_t deviceGeneration_ = 0;
  uint64_t generation_ = 1;
  uint64_t nextVolumeIndex_ = 0;
  uint64_t nextTable_ = 1;
};

// The partition layer as one caller sees it. Any caller given `volumes` may open and claim
// partitions; changing a disk's table takes `volumes:partition` as well, and the firmware's boot
// entries `volumes:boot`.
class CallerRegistry : public rpc::VolumeRegistry::Service {
public:
  CallerRegistry(Registry &registry, std::string application, bool partitions, bool boots)
      : registry_(registry), application_(std::move(application)), partitions_(partitions),
        boots_(boots) {}

  base::rpc::Handled list(ListContext context) override {
    return registry_.list(std::move(context));
  }
  base::rpc::Handled open(OpenContext context) override {
    return registry_.open(std::move(context));
  }
  base::rpc::Handled watch(WatchContext context) override {
    return registry_.watch(std::move(context));
  }
  base::rpc::Handled describe(DescribeContext context) override {
    return registry_.describe(std::move(context));
  }
  base::rpc::Handled claim(ClaimContext context) override {
    return registry_.claim(std::move(context));
  }
  base::rpc::Handled disks(DisksContext context) override {
    return registry_.disks(std::move(context));
  }
  base::rpc::Handled openDisk(OpenDiskContext context) override {
    return registry_.openDisk(std::move(context));
  }

  base::rpc::Handled layOut(LayOutContext context) override {
    if (!partitions_) {
      desktop::base::logWarning("%s asked to partition a disk without declaring volumes:%s.",
                                application_.c_str(), kPartitionScope);
      context.fail(SystemCallError::kAccessDenied);
      return {};
    }
    return registry_.layOut(std::move(context));
  }

  base::rpc::Handled bootEntries(BootEntriesContext context) override {
    if (!mayBoot()) {
      context.fail(SystemCallError::kAccessDenied);
      return {};
    }
    return registry_.bootEntries(std::move(context));
  }
  base::rpc::Handled addBootEntry(AddBootEntryContext context) override {
    if (!mayBoot()) {
      context.fail(SystemCallError::kAccessDenied);
      return {};
    }
    return registry_.addBootEntry(std::move(context));
  }

  static constexpr const char *kPartitionScope = "partition";
  static constexpr const char *kBootScope = "boot";

private:
  bool mayBoot() const {
    if (!boots_) {
      desktop::base::logWarning(
          "%s asked for the firmware's boot entries without declaring volumes:%s.",
          application_.c_str(), kBootScope);
    }
    return boots_;
  }

  Registry &registry_;
  const std::string application_;
  const bool partitions_;
  const bool boots_;
};

// Called by the Loader when someone opens this service's name.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Registry &registry)
      : executor_(executor), registry_(registry) {}

  base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto partitions = false;
    auto boots = false;
    for (auto scope : context.params().getScopes()) {
      std::string_view name = scope.cStr();
      partitions = partitions || (name == CallerRegistry::kPartitionScope);
      boots = boots || (name == CallerRegistry::kBootScope);
    }

    Caller caller;
    caller.registry = std::make_unique<CallerRegistry>(
        registry_, context.params().getApplication().cStr(), partitions, boots);
    caller.server = std::make_unique<rpc::VolumeRegistry::Server>(
        executor_, context.paramHandles.client.take(), *caller.registry);
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // A caller's server and what it serves, which is destroyed after it.
  struct Caller {
    std::unique_ptr<CallerRegistry> registry;
    std::unique_ptr<rpc::VolumeRegistry::Server> server;
  };

  base::Executor &executor_;
  Registry &registry_;
  std::vector<Caller> callers_;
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

  auto registryChannel = desktop::base::connectRegistry();
  desktop::volumes::Registry registry(executor, std::move(registryChannel));

  try {
    // Read the tables first, then serve, on the one executor, as the Device Manager enumerates
    // before serving. The Loader is inside the open() that started this process, waiting for the
    // connect below, so the first list() sees every volume.
    desktop::volumes::ProviderImplementation answering(executor, registry);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);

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
