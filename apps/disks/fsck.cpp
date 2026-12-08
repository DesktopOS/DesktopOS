/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   fsck: checks and repairs a volume
 *   Desktop Core Program
 **********************************************************/
#include "console.h"

#include <base/executor.h>
#include <base/registry.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Scrubs a mounted volume: every block its checkpoint and snapshots reach is read and checked
// against the pointer naming it, a damaged copy of a mirrored block is written again from the good
// one, and what nothing could repair is listed. With --repair, repairs a volume instead, claiming
// its partition from the partition layer so nothing has it mounted meanwhile. See
// services/storage.md#scrubbing and #repairing.
namespace {

namespace setup = desktop::setup;

constexpr const char *kProgram = "fsck";

int usage(int status) {
  fprintf(status ? stderr : stdout,
          "usage: fsck VOLUME\n"
          "       fsck --repair [--holes] PARTITION\n"
          "Reads every block of the volume VOLUME is on, such as /User or /Volumes/Backup, and\n"
          "checks it, writing a damaged copy of a block kept twice again from its other copy.\n"
          "VOLUME can be a partition too, as mkdesktopfs --list shows it, which is how to name a\n"
          "system volume that is not the running one; it is checked against its seal.\n"
          "  --repair  repairs the volume PARTITION holds, named as mkdesktopfs --list shows it\n"
          "            or by where it is mounted, which is not mounted meanwhile: frees what\n"
          "            nothing reaches, and puts back what no directory names\n"
          "  --holes   with --repair, makes damaged file data holes, so the rest reads\n"
          "Exits 1 if anything is damaged that could not be repaired.\n");
  return status;
}

// Prints what a pass found, from the results of Vfs.scrub or FileSystem.repair. True if nothing
// was left damaged.
template <typename Report> bool printReport(const Report &report) {
  printf("  %llu block(s) read, and %llu written again from a good copy.\n",
         static_cast<unsigned long long>(report.getChecked()),
         static_cast<unsigned long long>(report.getRepaired()));
  if (report.getSingle()) {
    printf("  %llu block(s) of metadata have one copy, written where no pair was free.\n",
           static_cast<unsigned long long>(report.getSingle()));
  }
  if (!report.getDamaged()) {
    return true;
  }
  printf("  %llu block(s) are damaged and could not be repaired:\n",
         static_cast<unsigned long long>(report.getDamaged()));
  for (auto line : report.getDamage()) {
    printf("    %s\n", line.cStr());
  }
  return false;
}

desktop::base::Task check(desktop::base::Executor &executor, std::string path, int &result) {
  result = 1;
  auto opened = co_await desktop::base::openService(executor, "vfs");
  if (!opened.ok()) {
    fprintf(stderr, "%s: could not reach the namespace (%ld).\n", kProgram,
            static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);
  transport.start();

  // The mount the path is on: the one whose target is the longest leading part of it.
  std::string target;
  auto mounts = co_await vfs.mountsRequest().send();
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      std::string_view candidate = mount.getTarget().cStr();
      auto inside =
          path.starts_with(candidate) && ((path.size() == candidate.size()) ||
                                          (path[candidate.size()] == '/') || (candidate == "/"));
      if (inside && (candidate.size() > target.size())) {
        target = candidate;
      }
    }
  }
  if (target.empty()) {
    fprintf(stderr, "%s: no volume is mounted at %s.\n", kProgram, path.c_str());
    transport.close();
    executor.stop();
    co_return;
  }

  printf("Scrubbing %s...\n", target.c_str());
  fflush(stdout);
  auto request = vfs.scrubRequest();
  request.setTarget(target.c_str());
  auto answer = co_await request.send();
  if (!answer.ok()) {
    fprintf(stderr,
            (answer.status() == desktop::SystemCallError::kNoCall)
                ? "%s: %s is not a volume that can be scrubbed.\n"
                : "%s: %s could not be scrubbed (%ld).\n",
            kProgram, target.c_str(), static_cast<long>(answer.status()));
    transport.close();
    executor.stop();
    co_return;
  }

  result = printReport(answer.results()) ? 0 : 1;
  transport.close();
  executor.stop();
}

// Finds the volume on the partition `named`: where it is mounted, for check(), or for a system
// volume that is not the running one, which is mounted nowhere, checks it against its seal here.
desktop::base::Task checkPartition(desktop::base::Executor &executor, std::string named,
                                   std::string &target, int &result) {
  result = 1;
  desktop::disks::Console console(kProgram);
  setup::Services services(executor, console);
  setup::Survey survey;
  if (!co_await services.connect() || !co_await setup::survey(services, survey)) {
    executor.stop();
    co_return;
  }

  const auto *partition = setup::find(survey, named);
  if (!partition || !partition->mount) {
    fprintf(stderr, partition ? "%s: %s holds no volume.\n" : "%s: %s does not exist.\n", kProgram,
            named.c_str());
    executor.stop();
    co_return;
  }
  target = partition->mount->target;
  if (!target.empty()) {
    executor.stop();
    co_return;
  }

  printf("Checking %s against its seal...\n", partition->name.c_str());
  fflush(stdout);
  auto request = services.vfs().verifySystemRequest();
  request.setSource(partition->name.c_str());
  auto answer = co_await request.send();
  if (answer.ok()) {
    printf("  It is the system volume sealed %s.\n", partition->mount->seal.c_str());
    result = 0;
  } else if (answer.status() == desktop::SystemCallError::kBadFormat) {
    printf("  It does not match its seal, %s.\n", partition->mount->seal.c_str());
  } else {
    fprintf(stderr, "%s: %s could not be checked (%ld).\n", kProgram, partition->name.c_str(),
            static_cast<long>(answer.status()));
  }
  executor.stop();
}

desktop::base::Task repair(desktop::base::Executor &executor, std::string named, bool holes,
                           int &result) {
  result = 1;
  desktop::disks::Console console(kProgram);
  setup::Services services(executor, console);
  setup::Survey survey;
  if (!co_await services.connect() || !co_await setup::survey(services, survey)) {
    executor.stop();
    co_return;
  }

  const auto *partition = setup::find(survey, named);
  if (!partition) {
    fprintf(stderr, "%s: no partition is %s; mkdesktopfs --list shows them.\n", kProgram,
            named.c_str());
    executor.stop();
    co_return;
  }
  const auto &name = partition->name;

  // Claiming a partition withdraws its mount, which the running system and the session's files
  // cannot go without.
  for (const auto *mount : {survey.system, survey.user}) {
    if (mount && (name == mount->source)) {
      fprintf(stderr,
              "%s: %s is the %s volume, which cannot be let go of while it runs; repair it from "
              "another system.\n",
              kProgram, name.c_str(), (mount == survey.system) ? "running system's" : "user");
      executor.stop();
      co_return;
    }
  }

  auto opened = co_await desktop::base::openService(executor, "filesystem.desktopfs");
  if (!opened.ok()) {
    fprintf(stderr, "%s: could not reach desktopfs (%ld); run it from the launcher's Run row.\n",
            kProgram, static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }
  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);
  transport.start();

  auto claim = services.volumes().claimRequest();
  claim.setName(name.c_str());
  auto claimed = co_await claim.send();
  if (!claimed.ok()) {
    fprintf(stderr, "%s: claiming %s failed (%ld).\n", kProgram, name.c_str(),
            static_cast<long>(claimed.status()));
    transport.close();
    executor.stop();
    co_return;
  }

  printf("Repairing %s%s...\n", name.c_str(), holes ? ", damaged file data made holes" : "");
  fflush(stdout);
  auto request = fileSystem.repairRequest();
  request.handles.volume = claimed.handles.volume.take();
  request.setHoles(holes);
  auto answer = co_await request.send();
  transport.close();
  if (!answer.ok()) {
    fprintf(stderr, "%s: %s could not be repaired (%ld); the log says why.\n", kProgram,
            name.c_str(), static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  auto report = answer.results();
  printf("  from the checkpoint of generation %llu%s.\n",
         static_cast<unsigned long long>(report.getGeneration()),
         report.getFellBack() ? ", an older one than the newest, which did not read whole" : "");
  auto whole = printReport(report);
  printf("  %llu block(s) freed that nothing reached, %llu marked used that were marked free.\n",
         static_cast<unsigned long long>(report.getFreed()),
         static_cast<unsigned long long>(report.getClaimed()));
  if (report.getNumbers() || report.getReattached() || report.getHoles()) {
    printf("  %llu object number(s) corrected, %llu object(s) put back, %llu block(s) made "
           "holes.\n",
           static_cast<unsigned long long>(report.getNumbers()),
           static_cast<unsigned long long>(report.getReattached()),
           static_cast<unsigned long long>(report.getHoles()));
  }

  // The partition comes back once the repair lets go of it, and the VFS mounts it again.
  auto mount = co_await setup::mountedAgain(services, *partition);
  if (mount) {
    printf("Mounted again at %s.\n", mount->target.c_str());
  } else {
    fprintf(stderr, "%s: %s was not mounted again.\n", kProgram, name.c_str());
  }
  result = ((whole || (holes && (report.getHoles() >= report.getDamaged()))) && mount) ? 0 : 1;
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::string volume;
  auto repairing = false;
  auto holes = false;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    }
    if (argument == "--repair") {
      repairing = true;
    } else if (argument == "--holes") {
      holes = true;
    } else if (!argument.starts_with("-") && volume.empty()) {
      volume = argument;
    } else {
      return usage(2);
    }
  }
  if (volume.empty() || (holes && !repairing)) {
    return usage(2);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  if (repairing) {
    executor.spawn(repair(executor, volume, holes, result));
    executor.run();
    return result;
  }

  // The volume a path's links lead to, or else the one on a partition.
  std::string target;
  if (char resolved[PATH_MAX]; realpath(volume.c_str(), resolved)) {
    target = resolved;
  } else {
    executor.spawn(checkPartition(executor, volume, target, result));
    executor.run();
    if (target.empty()) {
      return result;
    }
  }

  desktop::base::Executor checking;
  if (!checking.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }
  checking.spawn(check(checking, target, result));
  checking.run();
  return result;
}
