/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   snapshot: takes, lists, forgets, mounts and reverts to snapshots
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/server.h>
#include <errno.h>
#include <fcntl.h>
#include <functional>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Snapshots of a volume, through the namespace (Vfs.snapshots and the calls after it), which only a
// program given vfs:snapshot may change, so all but `list` are run from the launcher's Run row. See
// services/storage.md#snapshots, and #sending-and-receiving for `send` and `receive`.
namespace {

constexpr const char *kProgram = "snapshot";

int usage(int status) {
  fprintf(
      status ? stderr : stdout,
      "usage: snapshot list [VOLUME]\n"
      "       snapshot take VOLUME NAME\n"
      "       snapshot forget VOLUME NAME\n"
      "       snapshot mount VOLUME NAME\n"
      "       snapshot unmount MOUNTED\n"
      "       snapshot revert VOLUME NAME\n"
      "       snapshot revert --cancel VOLUME\n"
      "       snapshot send VOLUME NAME [--from OLDER] TO\n"
      "       snapshot receive FILE REPLICA\n"
      "Keeps the volume VOLUME is on, such as /User or /Volumes/Backup, as it is now under NAME,\n"
      "and lists, forgets, mounts and returns to what was kept, and copies it to other volumes.\n"
      "  list     each snapshot, when it was taken and what forgetting it would free; every\n"
      "           volume's without VOLUME\n"
      "  take     keeps the volume as it is now\n"
      "  forget   drops a snapshot, freeing what only it held; one that is mounted is\n"
      "           unmounted first\n"
      "  mount    mounts a snapshot read-only under /Volumes, as \"LABEL (NAME)\"\n"
      "  unmount  withdraws a snapshot mounted at MOUNTED\n"
      "  revert   returns the volume to its newest snapshot, NAME, losing everything since; a\n"
      "           volume the system can let go of is mounted again at once, and the user\n"
      "           volume when the system next starts. --cancel takes that back until then\n"
      "  send     copies NAME to TO: when TO is where a volume is mounted, into that volume,\n"
      "           which becomes a replica of VOLUME, holding NAME as a snapshot of its own;\n"
      "           otherwise to a new file at TO, as a stream that receive takes. Everything is\n"
      "           copied, or with --from, what changed since OLDER, which the replica must have\n"
      "           as its newest snapshot; sent to a replica, OLDER is found if not given\n"
      "  receive  copies the stream in FILE into REPLICA, which holds nothing yet or holds the\n"
      "           snapshot the stream starts from as its newest\n"
      "A replica is read-only, but for receiving, forgetting and reverting. A stream cut short\n"
      "leaves it taking only that stream, which sent again finishes, or a revert to its\n"
      "newest snapshot undoes. A stream is not encrypted, whether or not its volume is.\n"
      "Every command but list is run from the launcher's Run row.\n");
  return status;
}

// What a failed call said, for a person.
const char *why(desktop::SystemCallError status) {
  switch (status) {
  case desktop::SystemCallError::kAccessDenied:
    return "this program was not given vfs:snapshot; run it from the launcher's Run row";
  case desktop::SystemCallError::kNotFound:
    return "there is no such snapshot";
  case desktop::SystemCallError::kExists:
    return "that name is taken";
  case desktop::SystemCallError::kInvalid:
    return "that cannot be done to it; only the newest snapshot can be reverted to";
  case desktop::SystemCallError::kNoMemory:
    return "the volume is too full";
  case desktop::SystemCallError::kBusy:
    return "it is mounted or being sent, the volume is converting to another key, a revert is "
           "waiting, or it is part way through receiving another stream";
  case desktop::SystemCallError::kNoCall:
    return "its file system keeps no snapshots";
  default:
    return "it failed; the log says why";
  }
}

// What a failed receive said, for a person.
const char *whyNotReceived(desktop::SystemCallError status) {
  switch (status) {
  case desktop::SystemCallError::kAccessDenied:
    return "this program was not given vfs:snapshot, or the volume is the system's or the user "
           "volume, locked, or on a device that cannot be written";
  case desktop::SystemCallError::kInvalid:
    return "that is not a stream";
  case desktop::SystemCallError::kExists:
    return "the volume holds files already, or the snapshot sent; a stream of everything goes "
           "to a volume holding nothing";
  case desktop::SystemCallError::kNotFound:
    return "the volume's newest snapshot is not the one the stream starts from";
  case desktop::SystemCallError::kBusy:
    return "the volume is converting to another key, waiting to revert, or part way through "
           "receiving another stream, which sent again finishes, or a revert to its newest "
           "snapshot undoes";
  case desktop::SystemCallError::kBadFormat:
    return "the stream did not arrive whole; sending it again finishes it";
  case desktop::SystemCallError::kNoMemory:
    return "the volume is too full; sending it again once there is room finishes it";
  default:
    return "it failed; the log says why";
  }
}

// A Stream read from what a Read gives it, until that answers nothing: a file, or another stream.
class Forwarding : public desktop::rpc::Stream::Service {
public:
  using Read = std::function<desktop::base::Async<bool>(uint32_t, std::vector<uint8_t> &)>;
  explicit Forwarding(Read read) : read_(std::move(read)) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    std::vector<uint8_t> bytes;
    if (!co_await read_(std::min<uint32_t>(context.params().getCount(), kMostPerReply), bytes)) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    moved += bytes.size();
    auto data = context.results().initData(static_cast<unsigned>(bytes.size()));
    memcpy(data.begin(), bytes.data(), bytes.size());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

  // What one reply can carry, under the kernel's 64 KiB message limit.
  static constexpr uint32_t kMostPerReply = 32 * 1024;

  uint64_t moved = 0;

private:
  Read read_;
};

// A stream a volume sends, read through its channel.
class Sent {
public:
  Sent(desktop::base::Executor &executor, desktop::base::Channel channel)
      : transport_(executor, std::move(channel), desktop::rpc::Stream::kInterfaceId),
        stream_(transport_) {
    transport_.start();
  }
  ~Sent() { transport_.close(); }

  // Appends up to `count` bytes; none once the stream has ended. False if the volume could not be
  // read.
  desktop::base::Async<bool> read(uint32_t count, std::vector<uint8_t> &into) {
    auto request = stream_.readRequest();
    request.setCount(count);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    auto data = answer.results().getData();
    into.insert(into.end(), data.begin(), data.end());
    co_return true;
  }

private:
  desktop::base::rpc::Client transport_;
  desktop::rpc::Stream::Client stream_;
};

// A number of bytes as a person reads it.
std::string sized(uint64_t bytes) {
  static constexpr const char *kUnits[] = {"bytes", "KB", "MB", "GB", "TB"};
  auto value = static_cast<double>(bytes);
  size_t unit = 0;
  while ((value >= 1000.0) && (unit + 1 < sizeof(kUnits) / sizeof(kUnits[0]))) {
    value /= 1000.0;
    ++unit;
  }
  char text[32];
  snprintf(text, sizeof(text), unit ? "%.1f %s" : "%.0f %s", value, kUnits[unit]);
  return text;
}

class Command {
public:
  explicit Command(desktop::base::Executor &executor) : executor_(executor) {}

  // The namespace, and its mount table.
  desktop::base::Async<bool> connect() {
    auto opened = co_await desktop::base::openService(executor_, "vfs");
    if (!opened.ok()) {
      fprintf(stderr, "%s: could not reach the namespace (%ld).\n", kProgram,
              static_cast<long>(opened.status()));
      co_return false;
    }
    transport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, opened.handles.service.take(), desktop::rpc::Vfs::kInterfaceId);
    vfs_ = std::make_unique<desktop::rpc::Vfs::Client>(*transport_);
    transport_->start();

    auto mounts = co_await vfs_->mountsRequest().send();
    if (!mounts.ok()) {
      fprintf(stderr, "%s: could not read the mount table (%ld).\n", kProgram,
              static_cast<long>(mounts.status()));
      co_return false;
    }
    for (auto mount : mounts.results().getMounts()) {
      mounts_.push_back({mount.getTarget().cStr(), mount.getSnapshot().cStr(),
                         mount.getSnapshotOf().cStr(), mount.getReadOnly(), mount.getLocked()});
    }
    co_return true;
  }

  void close() {
    if (transport_) {
      transport_->close();
    }
  }

  desktop::rpc::Vfs::Client &vfs() { return *vfs_; }

  struct Mount {
    std::string target;
    std::string snapshot;
    std::string of;
    bool readOnly = false;
    bool locked = false;
  };
  const std::vector<Mount> &mounts() const { return mounts_; }

  // Whether a mount is a volume of its own: the user volume, or one under /Volumes.
  static bool isVolume(const Mount &mount) {
    return (mount.target == "/User") || mount.target.starts_with("/Volumes/");
  }

  // The mount a path is on: the one whose target is the longest leading part of it, as fsck finds
  // it. Null, having said why, if there is none.
  const Mount *mountOf(const std::string &named) const {
    char resolved[PATH_MAX];
    if (!realpath(named.c_str(), resolved)) {
      fprintf(stderr, "%s: %s does not exist.\n", kProgram, named.c_str());
      return nullptr;
    }
    std::string_view path = resolved;
    const Mount *found = nullptr;
    for (const auto &mount : mounts_) {
      std::string_view candidate = mount.target;
      auto inside =
          path.starts_with(candidate) && ((path.size() == candidate.size()) ||
                                          (path[candidate.size()] == '/') || (candidate == "/"));
      if (inside && (!found || (candidate.size() > found->target.size()))) {
        found = &mount;
      }
    }
    if (!found) {
      fprintf(stderr, "%s: no volume is mounted at %s.\n", kProgram, named.c_str());
    }
    return found;
  }

  // The mount of a volume whose snapshots can change, having said why if it is not one: a replica,
  // read-only as it is, if `replicas`.
  desktop::base::Async<const Mount *> changeable(const std::string &named, bool replicas) {
    const auto *mount = mountOf(named);
    if (!mount) {
      co_return nullptr;
    }
    auto replica = false;
    if (mount->readOnly && mount->snapshot.empty() && !mount->locked) {
      std::vector<Snapshot> kept;
      std::string of;
      replica = co_await snapshots(*mount, kept, of) && !of.empty();
    }
    const char *problem = !isVolume(*mount)          ? "is no volume of its own"
                          : !mount->snapshot.empty() ? "is a snapshot"
                          : mount->locked            ? "is locked"
                          : (replica && !replicas)
                              ? "is a replica, whose snapshots are those it receives"
                          : (mount->readOnly && !replica) ? "is read-only"
                                                          : nullptr;
    if (problem) {
      fprintf(stderr, "%s: %s %s.\n", kProgram, mount->target.c_str(), problem);
      co_return nullptr;
    }
    co_return mount;
  }

  struct Snapshot {
    std::string name;
    std::vector<uint8_t> uuid;
    bool received = false;
  };

  // A volume's snapshots, oldest first, and what it is a replica of, empty for a volume that is
  // not one. False if they could not be read.
  desktop::base::Async<bool> snapshots(const Mount &mount, std::vector<Snapshot> &into,
                                       std::string &of) {
    auto request = vfs_->snapshotsRequest();
    request.setTarget(mount.target.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    for (auto snapshot : answer.results().getSnapshots()) {
      auto uuid = snapshot.getUuid();
      into.push_back(
          {snapshot.getName().cStr(), {uuid.begin(), uuid.end()}, snapshot.getReceived()});
    }
    of = answer.results().getReplicaOf().cStr();
    co_return true;
  }

  // The mount at exactly `named`, or null.
  const Mount *mountAt(const std::string &named) const {
    char resolved[PATH_MAX];
    if (!realpath(named.c_str(), resolved)) {
      return nullptr;
    }
    for (const auto &mount : mounts_) {
      if (mount.target == resolved) {
        return &mount;
      }
    }
    return nullptr;
  }

  // Prints one volume's snapshots. False if they could not be read.
  desktop::base::Async<bool> list(const Mount &mount, bool quiet) {
    auto request = vfs_->snapshotsRequest();
    request.setTarget(mount.target.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      if (!quiet) {
        fprintf(stderr, "%s: the snapshots of %s could not be read: %s.\n", kProgram,
                mount.target.c_str(), why(answer.status()));
      }
      co_return quiet;
    }

    auto kept = answer.results().getSnapshots();
    std::string of = answer.results().getReplicaOf().cStr();
    auto receiving = answer.results().getReceiving()
                         ? ", part way through receiving a stream, which sent again finishes"
                         : "";
    if (!kept.size()) {
      if (!quiet && of.empty()) {
        printf("%s keeps no snapshots.\n", mount.target.c_str());
      } else if (!quiet || !of.empty()) {
        printf("%s is a replica of %s%s, and keeps no snapshots.\n", mount.target.c_str(),
               of.c_str(), receiving);
      }
      co_return true;
    }

    if (of.empty()) {
      printf("%s:\n", mount.target.c_str());
    } else {
      printf("%s, a replica of %s%s:\n", mount.target.c_str(), of.c_str(), receiving);
    }
    auto blockSize = answer.results().getBlockSize();
    for (auto snapshot : kept) {
      char when[64] = "an unknown time";
      auto seconds = static_cast<time_t>(snapshot.getTime());
      struct tm local = {};
      if (seconds && localtime_r(&seconds, &local)) {
        strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &local);
      }

      std::string mounted;
      for (const auto &other : mounts_) {
        if ((other.of == mount.target) && (other.snapshot == snapshot.getName().cStr())) {
          mounted = ", mounted at " + other.target;
        }
      }
      printf("  %s, taken %s%s, holding %s alone%s%s\n", snapshot.getName().cStr(), when,
             snapshot.getReceived() ? " and received" : "",
             sized(snapshot.getHeldBlocks() * blockSize).c_str(), mounted.c_str(),
             snapshot.getReverting() ? ", which the volume returns to when next mounted" : "");
    }
    co_return true;
  }

  // Receives what `read` gives into the volume mounted at `target`, serving it as a Stream the
  // volume reads. The snapshot it ends in, or empty having said why not.
  desktop::base::Async<std::string> receive(const std::string &target, Forwarding::Read read,
                                            uint64_t &moved) {
    auto [served, given] = desktop::base::Channel::create();
    Forwarding forwarding(std::move(read));
    desktop::rpc::Stream::Server server(executor_, std::move(served), forwarding);
    server.start();

    auto request = vfs_->receiveRequest();
    request.setTarget(target.c_str());
    request.handles.stream = std::move(given);
    auto answer = co_await request.send();
    server.stop();
    moved = forwarding.moved;
    if (!answer.ok()) {
      fprintf(stderr, "%s: %s did not receive the stream: %s.\n", kProgram, target.c_str(),
              whyNotReceived(answer.status()));
      co_return std::string();
    }
    co_return std::string(answer.results().getSnapshot().cStr());
  }

  // A stream of the snapshot `name` of the volume mounted at `target`, since `from`; empty, having
  // said why, if there is none.
  desktop::base::Async<desktop::base::Channel>
  send(const std::string &target, const std::string &name, const std::string &from) {
    auto request = vfs_->sendRequest();
    request.setTarget(target.c_str());
    request.setName(name.c_str());
    request.setFrom(from.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      fprintf(stderr, "%s: \"%s\" of %s could not be sent: %s.\n", kProgram, name.c_str(),
              target.c_str(),
              (answer.status() == desktop::SystemCallError::kInvalid)
                  ? "the snapshot to send since is not older"
                  : why(answer.status()));
      co_return desktop::base::Channel();
    }
    co_return answer.handles.stream.take();
  }

  desktop::base::Executor &executor() { return executor_; }

private:
  desktop::base::Executor &executor_;
  std::unique_ptr<desktop::base::rpc::Client> transport_;
  std::unique_ptr<desktop::rpc::Vfs::Client> vfs_;
  std::vector<Mount> mounts_;
};

// snapshot send VOLUME NAME [--from OLDER] TO.
desktop::base::Async<bool> send(Command &command, const std::vector<std::string> &arguments) {
  std::string from;
  std::vector<std::string> operands;
  for (size_t at = 1; at < arguments.size(); ++at) {
    if ((arguments[at] == "--from") && (at + 1 < arguments.size())) {
      from = arguments[++at];
    } else {
      operands.push_back(arguments[at]);
    }
  }
  if (operands.size() != 3) {
    co_return usage(2) == 0;
  }
  const auto *mount = co_await command.changeable(operands[0], true);
  if (!mount) {
    co_return false;
  }
  const auto &name = operands[1];
  const auto &to = operands[2];
  auto source = mount->target;

  // Into a volume: from the snapshot of this one that is the replica's newest, unless told.
  const auto *replica = command.mountAt(to);
  if (replica && (replica->target == source)) {
    fprintf(stderr, "%s: a volume cannot be sent to itself.\n", kProgram);
    co_return false;
  }
  if (replica) {
    std::vector<Command::Snapshot> theirs;
    std::vector<Command::Snapshot> ours;
    std::string of;
    std::string ignored;
    if (!co_await command.snapshots(*replica, theirs, of) ||
        !co_await command.snapshots(*mount, ours, ignored)) {
      fprintf(stderr, "%s: the snapshots of %s or %s could not be read.\n", kProgram,
              source.c_str(), replica->target.c_str());
      co_return false;
    }
    if (from.empty() && !theirs.empty()) {
      for (const auto &one : ours) {
        if (one.uuid == theirs.back().uuid) {
          from = one.name;
        }
      }
      if (from.empty()) {
        fprintf(stderr,
                "%s: %s's newest snapshot, \"%s\", is none of %s's, so only all of \"%s\" "
                "could be sent, which goes to a volume holding nothing.\n",
                kProgram, replica->target.c_str(), theirs.back().name.c_str(), source.c_str(),
                name.c_str());
        co_return false;
      }
    }
    if (from == name) {
      printf("%s holds \"%s\" already.\n", replica->target.c_str(), name.c_str());
      co_return true;
    }

    auto channel = co_await command.send(source, name, from);
    if (!channel.valid()) {
      co_return false;
    }
    Sent sent(command.executor(), std::move(channel));
    uint64_t moved = 0;
    auto received = co_await command.receive(
        replica->target,
        [&sent](uint32_t count, std::vector<uint8_t> &into) { return sent.read(count, into); },
        moved);
    if (received.empty()) {
      co_return false;
    }
    printf("%s received \"%s\" of %s%s%s, %s.\n", replica->target.c_str(), received.c_str(),
           source.c_str(), from.empty() ? "" : ", what changed since ", from.c_str(),
           sized(moved).c_str());
    co_return true;
  }

  // Into a new file, which is not left behind holding part of a stream.
  auto descriptor = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) {
    fprintf(stderr, "%s: %s could not be made: %s.\n", kProgram, to.c_str(), strerror(errno));
    co_return false;
  }
  auto channel = co_await command.send(source, name, from);
  auto ok = channel.valid();
  uint64_t moved = 0;
  if (ok) {
    Sent sent(command.executor(), std::move(channel));
    for (std::vector<uint8_t> bytes;; bytes.clear()) {
      if (!co_await sent.read(Forwarding::kMostPerReply, bytes)) {
        fprintf(stderr, "%s: %s could not be read; the log says why.\n", kProgram, source.c_str());
        ok = false;
        break;
      }
      if (bytes.empty()) {
        break;
      }
      if (write(descriptor, bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size())) {
        fprintf(stderr, "%s: %s could not be written: %s.\n", kProgram, to.c_str(),
                strerror(errno));
        ok = false;
        break;
      }
      moved += bytes.size();
    }
  }
  ok = ok && !fsync(descriptor);
  close(descriptor);
  if (!ok) {
    unlink(to.c_str());
    co_return false;
  }
  printf("\"%s\" of %s%s%s is in %s, %s.\n", name.c_str(), source.c_str(),
         from.empty() ? "" : ", what changed since ", from.c_str(), to.c_str(),
         sized(moved).c_str());
  co_return true;
}

// snapshot receive FILE REPLICA.
desktop::base::Async<bool> receive(Command &command, const std::vector<std::string> &arguments) {
  const auto *replica = command.mountAt(arguments[2]);
  if (!replica) {
    fprintf(stderr, "%s: no volume is mounted at %s.\n", kProgram, arguments[2].c_str());
    co_return false;
  }
  auto descriptor = open(arguments[1].c_str(), O_RDONLY);
  if (descriptor < 0) {
    fprintf(stderr, "%s: %s could not be opened: %s.\n", kProgram, arguments[1].c_str(),
            strerror(errno));
    co_return false;
  }
  uint64_t moved = 0;
  auto received = co_await command.receive(
      replica->target,
      [descriptor](uint32_t count, std::vector<uint8_t> &into) -> desktop::base::Async<bool> {
        auto at = into.size();
        into.resize(at + count);
        auto got = read(descriptor, into.data() + at, count);
        into.resize(at + static_cast<size_t>(std::max<ssize_t>(got, 0)));
        co_return got >= 0;
      },
      moved);
  close(descriptor);
  if (received.empty()) {
    co_return false;
  }
  printf("%s received \"%s\" from %s, %s.\n", replica->target.c_str(), received.c_str(),
         arguments[1].c_str(), sized(moved).c_str());
  co_return true;
}

desktop::base::Task run(desktop::base::Executor &executor, std::vector<std::string> arguments,
                        int &result) {
  result = 1;
  Command command(executor);
  if (!co_await command.connect()) {
    executor.stop();
    co_return;
  }

  auto failed = [&](const char *what, desktop::SystemCallError status) {
    fprintf(stderr, "%s: %s: %s.\n", kProgram, what, why(status));
  };

  const auto &verb = arguments[0];
  if (verb == "list") {
    if (arguments.size() == 2) {
      const auto *mount = command.mountOf(arguments[1]);
      result = (mount && co_await command.list(*mount, false)) ? 0 : 1;
    } else {
      // Every volume's, but snapshots mounted as volumes, which have none, and locked volumes,
      // which cannot say.
      result = 0;
      for (const auto &mount : command.mounts()) {
        if (mount.snapshot.empty() && !mount.locked && command.isVolume(mount) &&
            !co_await command.list(mount, true)) {
          result = 1;
        }
      }
    }
  } else if ((verb == "take") || (verb == "forget")) {
    const auto *mount = co_await command.changeable(arguments[1], verb == "forget");
    if (mount) {
      const auto &name = arguments[2];
      auto taking = verb == "take";
      desktop::SystemCallError status;
      if (taking) {
        auto request = command.vfs().snapshotRequest();
        request.setTarget(mount->target.c_str());
        request.setName(name.c_str());
        status = (co_await request.send()).status();
      } else {
        auto request = command.vfs().forgetRequest();
        request.setTarget(mount->target.c_str());
        request.setName(name.c_str());
        status = (co_await request.send()).status();
      }
      if (status == desktop::SystemCallError::kSuccess) {
        printf(taking ? "%s is kept as \"%s\".\n" : "%s no longer keeps \"%s\".\n",
               mount->target.c_str(), name.c_str());
        result = 0;
      } else {
        failed(taking ? "the volume was not kept" : "the snapshot was not forgotten", status);
      }
    }
  } else if (verb == "mount") {
    const auto *mount = co_await command.changeable(arguments[1], true);
    if (mount) {
      auto request = command.vfs().mountSnapshotRequest();
      request.setTarget(mount->target.c_str());
      request.setName(arguments[2].c_str());
      auto answer = co_await request.send();
      if (answer.ok()) {
        printf("\"%s\" of %s is mounted at %s.\n", arguments[2].c_str(), mount->target.c_str(),
               answer.results().getMounted().cStr());
        result = 0;
      } else {
        failed("the snapshot was not mounted", answer.status());
      }
    }
  } else if (verb == "unmount") {
    const auto *mount = command.mountOf(arguments[1]);
    if (mount && mount->snapshot.empty()) {
      fprintf(stderr, "%s: %s is not a snapshot.\n", kProgram, mount->target.c_str());
    } else if (mount) {
      auto request = command.vfs().unmountSnapshotRequest();
      request.setTarget(mount->target.c_str());
      auto answer = co_await request.send();
      if (answer.ok()) {
        printf("%s is unmounted.\n", mount->target.c_str());
        result = 0;
      } else {
        failed("the snapshot was not unmounted", answer.status());
      }
    }
  } else if (verb == "revert") {
    auto cancelling = arguments[1] == "--cancel";
    const auto *mount = co_await command.changeable(arguments[cancelling ? 2 : 1], true);
    if (mount) {
      std::string name = cancelling ? "" : arguments[2];
      auto request = command.vfs().revertRequest();
      request.setTarget(mount->target.c_str());
      request.setName(name.c_str());
      auto answer = co_await request.send();
      if (!answer.ok()) {
        failed(cancelling ? "no revert was taken back" : "the volume was not reverted",
               answer.status());
      } else if (cancelling) {
        printf("%s will not be reverted.\n", mount->target.c_str());
        result = 0;
      } else if (answer.results().getRestart()) {
        printf("%s returns to \"%s\" when the system next starts; everything written to it until "
               "then is lost. snapshot revert --cancel takes that back.\n",
               mount->target.c_str(), name.c_str());
        result = 0;
      } else {
        printf("%s was returned to \"%s\" and mounted again.\n", mount->target.c_str(),
               name.c_str());
        result = 0;
      }
    }
  } else if (verb == "send") {
    result = co_await send(command, arguments) ? 0 : 1;
  } else if (verb == "receive") {
    result = co_await receive(command, arguments) ? 0 : 1;
  }

  command.close();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::vector<std::string> arguments(argv + 1, argv + argc);
  if (!arguments.empty() && ((arguments[0] == "-h") || (arguments[0] == "--help"))) {
    return usage(0);
  }

  // How many operands each command takes.
  auto wants = [&](const std::string &verb) -> std::pair<size_t, size_t> {
    if (verb == "list") {
      return {1, 2};
    }
    if (verb == "unmount") {
      return {2, 2};
    }
    if ((verb == "take") || (verb == "forget") || (verb == "mount") || (verb == "revert") ||
        (verb == "receive")) {
      return {3, 3};
    }
    if (verb == "send") {
      return {4, 6};
    }
    return {0, 0};
  };
  if (arguments.empty()) {
    return usage(2);
  }
  auto [least, most] = wants(arguments[0]);
  if (!least || (arguments.size() < least) || (arguments.size() > most) ||
      ((arguments[0] != "revert") && (arguments[0] != "send") && (arguments.size() > 1) &&
       arguments[1].starts_with("-"))) {
    return usage(2);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  executor.spawn(run(executor, std::move(arguments), result));
  executor.run();
  return result;
}
