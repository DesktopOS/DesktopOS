/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   snapshot: takes, lists, forgets, mounts and reverts to snapshots
 *   Desktop Core Program
 **********************************************************/
#include <base/executor.h>
#include <base/registry.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <time.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Snapshots of a volume, through the namespace (Vfs.snapshots and the calls after it), which only a
// program given vfs:snapshot may change, so all but `list` are run from the launcher's Run row. See
// services/storage.md#snapshots.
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
      "Keeps the volume VOLUME is on, such as /User or /Volumes/Data, as it is now under NAME,\n"
      "and lists, forgets, mounts and returns to what was kept.\n"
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
    return "it is mounted, the volume is converting to another key, or a revert is waiting";
  case desktop::SystemCallError::kNoCall:
    return "its file system keeps no snapshots";
  default:
    return "it failed; the log says why";
  }
}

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

  // The mount of a volume whose snapshots can change, having said why if it is not one.
  const Mount *changeable(const std::string &named) const {
    const auto *mount = mountOf(named);
    if (!mount) {
      return nullptr;
    }
    const char *problem = !mount->target.starts_with("/Volumes/") ? "is no volume of its own"
                          : !mount->snapshot.empty()              ? "is a snapshot"
                          : mount->locked                         ? "is locked"
                          : mount->readOnly                       ? "is read-only"
                                                                  : nullptr;
    if (problem) {
      fprintf(stderr, "%s: %s %s.\n", kProgram, mount->target.c_str(), problem);
      return nullptr;
    }
    return mount;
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
    if (!kept.size()) {
      if (!quiet) {
        printf("%s keeps no snapshots.\n", mount.target.c_str());
      }
      co_return true;
    }

    printf("%s:\n", mount.target.c_str());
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
      printf("  %s, taken %s, holding %s alone%s%s\n", snapshot.getName().cStr(), when,
             sized(snapshot.getHeldBlocks() * blockSize).c_str(), mounted.c_str(),
             snapshot.getReverting() ? ", which the volume returns to when next mounted" : "");
    }
    co_return true;
  }

private:
  desktop::base::Executor &executor_;
  std::unique_ptr<desktop::base::rpc::Client> transport_;
  std::unique_ptr<desktop::rpc::Vfs::Client> vfs_;
  std::vector<Mount> mounts_;
};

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
        if (mount.snapshot.empty() && !mount.locked && mount.target.starts_with("/Volumes/") &&
            !co_await command.list(mount, true)) {
          result = 1;
        }
      }
    }
  } else if ((verb == "take") || (verb == "forget")) {
    const auto *mount = command.changeable(arguments[1]);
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
    const auto *mount = command.changeable(arguments[1]);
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
    const auto *mount = command.changeable(arguments[cancelling ? 2 : 1]);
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
    if ((verb == "take") || (verb == "forget") || (verb == "mount") || (verb == "revert")) {
      return {3, 3};
    }
    return {0, 0};
  };
  if (arguments.empty()) {
    return usage(2);
  }
  auto [least, most] = wants(arguments[0]);
  if (!least || (arguments.size() < least) || (arguments.size() > most) ||
      ((arguments[0] != "revert") && (arguments.size() > 1) && arguments[1].starts_with("-"))) {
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
