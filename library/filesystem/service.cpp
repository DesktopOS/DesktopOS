/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running a file system service
 *   Desktop File System Library
 **********************************************************/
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
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/entry.h>
#include <filesystem/served.h>
#include <filesystem/service.h>
#include <filesystem/volume.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <string>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>

// A file system service, over anything that speaks the Block class.
//
// It knows nothing about disks or partitions, and nothing about what is on one. It opens "volumes",
// asks the partition layer for one by name, and everything after that is block numbers within it --
// which is what the partition layer exists to make true, and why a volume speaks Block rather than
// something of its own.
//
// The format is a Format this is handed a way to make. Everything else -- reading a volume, caching
// its files' pages, answering the page faults on them -- is the rest of this library, so a program
// that reads a new format is this plus a decoder plus a manifest entry, and nothing else.
namespace desktop::filesystem {
namespace {

// A stream a format sends (Format::send), served as a Stream that answers reads, made as they ask:
// one read takes the format's next pieces until it has as many bytes as were asked for, or the
// stream has ended, when it answers what it has, and nothing after that. Holds the snapshots sent
// until the reader closes its channel.
class SendStream : public rpc::Stream::Service {
public:
  explicit SendStream(std::unique_ptr<Sending> sending) : sending_(std::move(sending)) {}

  // What one reply can carry, under the kernel's 64 KB message limit, as a descriptor's Stream
  // answers (library/base-cpp/spawn.cpp).
  static constexpr uint32_t kMostPerReply = 32 * 1024;

  base::rpc::Handled read(ReadContext context) override {
    auto count = std::min(context.params().getCount(), kMostPerReply);
    while ((held_.size() - at_ < count) && !ended_) {
      if (at_) {
        held_.erase(held_.begin(), held_.begin() + static_cast<long>(at_));
        at_ = 0;
      }
      auto before = held_.size();
      if (failed_ || !co_await sending_->next(held_)) {
        failed_ = true;
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      ended_ = held_.size() == before;
    }

    auto moved = std::min<size_t>(count, held_.size() - at_);
    auto data = context.results().initData(static_cast<unsigned>(moved));
    memcpy(data.begin(), held_.data() + at_, moved);
    at_ += moved;
    context.reply();
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  // Always ready: a read waits only for the volume.
  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

private:
  std::unique_ptr<Sending> sending_;
  std::vector<uint8_t> held_;
  size_t at_ = 0;
  bool ended_ = false;
  bool failed_ = false;
};

// A stream to receive (Format::receive), read from a channel speaking Stream.
class StreamIncoming : public Incoming {
public:
  StreamIncoming(base::Executor &executor, ChannelHandle channel)
      : transport_(executor, base::Channel(channel), rpc::Stream::kInterfaceId),
        stream_(transport_) {
    transport_.start();
  }
  ~StreamIncoming() override { transport_.close(); }

  StreamIncoming(const StreamIncoming &) = delete;
  StreamIncoming &operator=(const StreamIncoming &) = delete;

  base::Async<bool> read(size_t wanted, std::vector<uint8_t> &into) override {
    auto request = stream_.readRequest();
    request.setCount(static_cast<uint32_t>(std::min<size_t>(wanted, SendStream::kMostPerReply)));
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    auto data = answer.results().getData();
    into.insert(into.end(), data.begin(), data.end());
    co_return true;
  }

private:
  base::rpc::Client transport_;
  rpc::Stream::Client stream_;
};

class Mounter : public rpc::FileSystem::Service {
public:
  Mounter(base::Executor &executor, const std::function<std::unique_ptr<Format>()> &make)
      : executor_(executor),
        registryTransport_(executor, base::connectRegistry(), rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_), make_(make) {
    registryTransport_.start();
  }

  // Opens the partition layer once, before any caller can ask for a mount.
  base::Task reach() {
    auto request = registry_.openRequest();
    request.setName("volumes");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("The file system could not reach the partition layer: %ld.",
                              static_cast<long>(opened.status()));
    } else {
      volumesTransport_ = std::make_unique<base::rpc::Client>(
          executor_, opened.handles.service.take(), rpc::VolumeRegistry::kInterfaceId);
      volumes_ = std::make_unique<rpc::VolumeRegistry::Client>(*volumesTransport_);
      volumesTransport_->start();
    }

    executor_.stop();
  }

  // Whether this is the format `source` holds. What a probe reads is kept, so the mount that
  // follows a successful probe answers out of it, and adds only the format's verify(); see
  // Format::verify.
  base::rpc::Handled probe(ProbeContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);

    context.results().setRecognised(known != nullptr);
    context.results().setLabel(known ? known->volume->label().c_str() : "");
    context.results().setIdentifier(known ? known->volume->identifier().c_str() : "");
    context.results().setSeal(known ? known->volume->seal().c_str() : "");
    context.results().setFormat(known ? known->volume->format() : "");
    context.results().setLocked(known && known->volume->locked());
    context.results().setUserVolume(known && known->volume->userVolume());
    context.reply();
    co_return;
  }

  base::rpc::Handled unlock(UnlockContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!known->volume->locked()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    auto given = context.params().getKey();
    std::vector<uint8_t> key(given.begin(), given.end());
    auto opened = co_await known->volume->unlock(context.params().getGeneration(), key);
    std::fill(key.begin(), key.end(), 0);
    if (!opened) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto locked = known->volume->locked();
    if (!locked) {
      desktop::base::logInfo("%s is unlocked.", wanted.c_str());
    }
    context.results().setLocked(locked);
    context.reply();
    co_return;
  }

  base::rpc::Handled keyArea(KeyAreaContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::vector<uint8_t> area;
    if (!co_await known->volume->readKeyArea(area)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setArea(capnp::Data::Reader(area.data(), area.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled setKeyArea(SetKeyAreaContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto given = context.params().getArea();
    if (!co_await known->volume->writeKeyArea(std::vector<uint8_t>(given.begin(), given.end()))) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled renewIdentity(RenewIdentityContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!co_await known->volume->renewIdentity()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setIdentifier(known->volume->identifier().c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled setUserVolume(SetUserVolumeContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!co_await known->volume->setUserVolume(context.params().getUserVolume())) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled setLabel(SetLabelContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto status = co_await known->volume->setLabel(context.params().getLabel().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setLabel(known->volume->label().c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled convert(ConvertContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Encryption encryption;
    if (!known->volume->encryption(encryption)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto generation = context.params().getGeneration();
    if (encryption.converting) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    if (!known->volume->locked() && (encryption.key == generation)) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    auto given = context.params().getKey();
    std::vector<uint8_t> key(given.begin(), given.end());
    auto started = co_await known->volume->convert(generation, key);
    std::fill(key.begin(), key.end(), 0);
    if (!started) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled encryption(EncryptionContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Encryption encryption;
    if (!known->volume->encryption(encryption)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto results = context.results();
    results.setKey(encryption.key);
    results.setConverting(encryption.converting);
    results.setFrom(encryption.from);
    results.setDone(encryption.done);
    results.setTotal(encryption.total);
    results.setRewritten(encryption.rewritten);
    results.setStopped(encryption.stopped.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshot(SnapshotContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::string name = context.params().getName().cStr();
    if (auto status = co_await known->volume->snapshot(name); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    desktop::base::logInfo("%s kept as \"%s\".", wanted.c_str(), name.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshots(SnapshotsContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A format without snapshots has none to list.
    std::vector<SnapshotInfo> kept;
    (void)co_await known->volume->listSnapshots(kept);

    auto listed = context.results().initSnapshots(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < kept.size(); ++index) {
      listed[index].setName(kept[index].name.c_str());
      listed[index].setTime(kept[index].time);
      listed[index].setGeneration(kept[index].generation);
      listed[index].setHeldBlocks(kept[index].held);
      listed[index].setMounted(kept[index].mounted);
      listed[index].setReverting(kept[index].reverting);
      listed[index].setUuid(capnp::Data::Reader(kept[index].uuid.data(), kept[index].uuid.size()));
      listed[index].setReceived(kept[index].received);
    }

    Replica replica;
    if (known->volume->replica(replica)) {
      context.results().setReplicaOf(replica.of.c_str());
      context.results().setReceiving(replica.receiving);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled send(SendContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::unique_ptr<Sending> sending;
    if (auto status = co_await known->volume->send(context.params().getName().cStr(),
                                                   context.params().getFrom().cStr(), sending);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.handles.stream =
        base::Channel(streams_.serve(std::make_unique<SendStream>(std::move(sending))));
    context.reply();
    co_return;
  }

  base::rpc::Handled receive(ReceiveContext context) override {
    std::string wanted = context.params().getSource().cStr();
    auto channel = context.paramHandles.stream.take();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!channel.valid()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    StreamIncoming stream(executor_, channel.release());
    std::string snapshot;
    if (auto status = co_await known->volume->receive(stream, snapshot);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    desktop::base::logInfo("%s received \"%s\".", wanted.c_str(), snapshot.c_str());
    context.results().setSnapshot(snapshot.c_str());
    context.reply();
    co_return;
  }

  // A second Volume, over a reader of its own on the same partition, serving a format the volume's
  // own made for the snapshot, which reads nothing that changes while the snapshot is kept. Named
  // as its volume's source with the snapshot's name after it, which no partition's name holds.
  base::rpc::Handled openSnapshot(OpenSnapshotContext context) override {
    std::string wanted = context.params().getSource().cStr();
    std::string name = context.params().getName().cStr();
    const auto *known = co_await reach(wanted);
    if (!known || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto source = wanted + "@" + name;
    for (const auto &mounted : mounted_) {
      if (mounted->active && (mounted->name == source)) {
        context.fail(SystemCallError::kExists);
        co_return;
      }
    }

    std::unique_ptr<Format> format;
    if (auto status = co_await known->volume->openSnapshot(name, format);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto request = volumes_->openRequest();
    request.setName(wanted.c_str());
    auto opened = co_await request.send();
    std::unique_ptr<Volume> volume;
    try {
      volume = opened.ok()
                   ? std::make_unique<Volume>(
                         executor_, std::move(format),
                         std::make_unique<Reader>(executor_, opened.handles.volume.release()))
                   : nullptr;
    } catch (const std::exception &thrown) {
      desktop::base::logError("Reading a snapshot of %s failed: %s.", wanted.c_str(),
                              thrown.what());
    }
    if (!volume) {
      if (format) {
        format->detached();
      }
      context.fail(opened.ok() ? SystemCallError::kUnexpected : opened.status());
      co_return;
    }

    // Detached if it does not mount, which lets the snapshot be forgotten again.
    if (!co_await volume->mount()) {
      volume->detach();
      retired_.push_back(std::move(volume));
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }
    volume->restrict();

    desktop::base::logInfo("%s's snapshot \"%s\" is mounted as %s.", wanted.c_str(), name.c_str(),
                           source.c_str());
    auto mounted = std::make_unique<Mounted>();
    mounted->name = source;
    mounted->volume = std::move(volume);
    mounted_.push_back(std::move(mounted));
    context.results().setSnapshot(source.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled revert(RevertContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::string name = context.params().getName().cStr();
    if (auto status = co_await known->volume->revert(name); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled scrub(ScrubContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    ScrubReport report;
    if (!co_await known->volume->scrub(report)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    auto results = context.results();
    results.setChecked(report.checked);
    results.setRepaired(report.repaired);
    results.setDamaged(report.damaged);
    results.setSingle(report.single);
    auto damage = results.initDamage(static_cast<unsigned>(report.damage.size()));
    for (unsigned index = 0; index < report.damage.size(); ++index) {
      damage.set(index, report.damage[index].c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled repair(RepairContext context) override {
    auto channel = context.paramHandles.volume.take();
    if (!channel.valid()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::unique_ptr<Volume> volume;
    try {
      volume = std::make_unique<Volume>(executor_, make_(),
                                        std::make_unique<Reader>(executor_, channel.release()));
    } catch (const std::exception &thrown) {
      desktop::base::logError("Reading a volume to repair failed: %s.", thrown.what());
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    ScrubReport report;
    auto repaired = co_await volume->repair(context.params().getHoles(), report);

    // Held rather than destroyed, as a volume that would not mount is: its reader's client is read
    // by a detached coroutine. Repairs are rare enough that keeping it costs nothing worth having.
    retired_.push_back(std::move(volume));
    if (!repaired) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    auto results = context.results();
    results.setChecked(report.checked);
    results.setRepaired(report.repaired);
    results.setDamaged(report.damaged);
    results.setSingle(report.single);
    auto damage = results.initDamage(static_cast<unsigned>(report.damage.size()));
    for (unsigned index = 0; index < report.damage.size(); ++index) {
      damage.set(index, report.damage[index].c_str());
    }
    results.setGeneration(report.generation);
    results.setFellBack(report.fellBack);
    results.setFreed(report.freed);
    results.setClaimed(report.claimed);
    results.setNumbers(report.numbers);
    results.setReattached(report.reattached);
    results.setHoles(report.holes);
    context.reply();
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::string name = context.params().getName().cStr();
    if (auto status = co_await known->volume->forgetSnapshot(name);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    desktop::base::logInfo("%s no longer keeps \"%s\".", wanted.c_str(), name.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // An encrypted volume is mounted once it is given its key.
    if (known->volume->locked()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // Probing read only what identifies the volume. Checking the whole of it waits for a mount, so
    // a volume nothing mounts is never read end to end.
    if (!co_await known->volume->verify()) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // Narrowed to what this mount asked for, and never widened: probing mounted the volume as
    // writable as its device allows, and a caller that wants less says so here. See the note on
    // Volume::restrict.
    if (context.params().getReadOnly()) {
      known->volume->restrict();
    }

    context.results().setLabel(known->volume->label().c_str());
    context.results().setIdentifier(known->volume->identifier().c_str());
    context.results().setReadOnly(known->volume->readOnly());
    context.results().setFormat(known->volume->format());
    context.handles.root = base::Channel(known->volume->serveRoot());
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!co_await known->volume->flush()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Space room;
    if (!co_await known->volume->space(room)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    context.results().setBlockSize(room.blockSize);
    context.results().setTotalBlocks(room.totalBlocks);
    context.results().setFreeBlocks(room.freeBlocks);
    context.results().setFiles(room.files);
    context.results().setDiscardedBlocks(room.discardedBlocks);
    context.reply();
    co_return;
  }

  // Asked only of a volume already mounted: reaching for one would mount it.
  base::rpc::Handled writing(WritingContext context) override {
    const auto *known = held(context.params().getSource().cStr());
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto paths = known->volume->writing();
    auto listed = context.results().initPaths(static_cast<unsigned>(paths.size()));
    for (unsigned index = 0; index < paths.size(); ++index) {
      listed.set(index, paths[index].c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled eject(EjectContext context) override {
    std::string wanted = context.params().getSource().cStr();
    auto *known = held(wanted);
    if (!known) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await known->volume->eject()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    known->active = false;
    desktop::base::logInfo("Ejected %s.", wanted.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled unmount(UnmountContext context) override {
    std::string wanted = context.params().getSource().cStr();
    for (auto &mounted : mounted_) {
      if (mounted->active && (mounted->name == wanted)) {
        // Offline first: a crossed probe cannot find this mount once detach starts.
        mounted->active = false;
        mounted->volume->detach();
        desktop::base::logInfo("Unmounted %s.", wanted.c_str());
        context.reply();
        co_return;
      }
    }

    context.fail(SystemCallError::kNotFound);
    co_return;
  }

private:
  struct Mounted {
    std::string name;
    std::unique_ptr<Volume> volume;
    bool active = true;
  };

  // The volume called `source` if it is mounted, or null.
  Mounted *held(const std::string &source) {
    for (const auto &mounted : mounted_) {
      if (mounted->active && (mounted->name == source)) {
        return mounted.get();
      }
    }
    return nullptr;
  }

  // The volume called `source`, mounted if this is the first time anything asked. Null for one this
  // cannot read, which is the ordinary answer rather than a failure -- it is how a volume is
  // matched to a format.
  //
  // Mounted once and kept, which is what lets the namespace answer a second opening of a mount
  // point by mounting again rather than by giving away the one handle it holds. It is also what
  // makes two openings of one file share a pageset, the cache being the volume's.
  base::Async<const Mounted *> reach(const std::string &source) {
    for (const auto &mounted : mounted_) {
      if (mounted->active && (mounted->name == source)) {
        co_return mounted.get();
      }
    }

    if (!volumes_) {
      co_return nullptr;
    }

    auto request = volumes_->openRequest();
    request.setName(source.c_str());

    auto opened = co_await request.send();
    if (!opened.ok()) {
      // A name the partition layer does not know is the ordinary answer to a probe -- every file
      // system is asked about every source, including the ones that are not volumes at all -- so it
      // is only worth saying something about a volume that is there and would not open.
      if (opened.status() != SystemCallError::kNotFound) {
        desktop::base::logError("Opening the volume %s failed with %ld.", source.c_str(),
                                static_cast<long>(opened.status()));
      }

      co_return nullptr;
    }

    std::unique_ptr<Volume> volume;
    try {
      volume = std::make_unique<Volume>(
          executor_, make_(), std::make_unique<Reader>(executor_, opened.handles.volume.release()));
    } catch (const std::exception &thrown) {
      desktop::base::logError("Reading %s failed: %s.", source.c_str(), thrown.what());
      co_return nullptr;
    }

    if (!co_await volume->mount()) {
      // Held rather than destroyed: a started rpc::Client is read by a detached coroutine, and a
      // volume this format does not read is rare enough that keeping it costs nothing worth
      // reclaiming.
      retired_.push_back(std::move(volume));
      co_return nullptr;
    }

    desktop::base::logInfo("%s calls itself \"%s\".", source.c_str(), volume->label().c_str());
    auto mounted = std::make_unique<Mounted>();
    mounted->name = source;
    mounted->volume = std::move(volume);
    auto *result = mounted.get();
    mounted_.push_back(std::move(mounted));
    co_return result;
  }

  base::Executor &executor_;

  // Declared before the client reading it, so it is closed after the client is gone.
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::function<std::unique_ptr<Format>()> make_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumes_;

  std::vector<std::unique_ptr<Mounted>> mounted_;
  std::vector<std::unique_ptr<Volume>> retired_;

  // Streams being sent, each until its reader closes its channel.
  ServedChannels<SendStream, rpc::Stream::Server> streams_{executor_};
};

} // namespace

int serve(const char *what, const std::function<std::unique_ptr<Format>()> &make) {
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

  Mounter mounter(executor, make);

  try {
    // Reaching the partition layer first and answering afterwards, on the one executor, as the
    // Device Manager and the partition layer both do. The Loader is inside the open() that started
    // this process and is waiting for the connect below, so nothing can ask for a mount until this
    // has somewhere to mount from.
    FileSystemProvider answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);

    executor.spawn(mounter.reach());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not start: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("The %s file system's loop ended, which it should not have.", what);
  return 1;
}
} // namespace desktop::filesystem
