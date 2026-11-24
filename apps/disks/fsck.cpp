/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   fsck: checks a volume
 *   Desktop Core Program
 **********************************************************/
#include <base/executor.h>
#include <base/registry.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Scrubs a mounted volume: every block its checkpoint and snapshots reach is read and checked
// against the pointer naming it, a damaged copy of a mirrored block is written again from the good
// one, and what nothing could repair is listed. See services/storage.md#scrubbing.
namespace {

constexpr const char *kProgram = "fsck";

int usage(int status) {
  fprintf(status ? stderr : stdout,
          "usage: fsck VOLUME\n"
          "Reads every block of the volume VOLUME is on, such as /User or /Volumes/Data, and\n"
          "checks it, writing a damaged copy of a block kept twice again from its other copy.\n"
          "Exits 1 if anything is damaged that could not be repaired.\n");
  return status;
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

  auto report = answer.results();
  printf("  %llu block(s) read, and %llu written again from a good copy.\n",
         static_cast<unsigned long long>(report.getChecked()),
         static_cast<unsigned long long>(report.getRepaired()));
  if (report.getSingle()) {
    printf("  %llu block(s) of metadata have one copy, written where no pair was free.\n",
           static_cast<unsigned long long>(report.getSingle()));
  }
  if (report.getDamaged()) {
    printf("  %llu block(s) are damaged and could not be repaired:\n",
           static_cast<unsigned long long>(report.getDamaged()));
    for (auto line : report.getDamage()) {
      printf("    %s\n", line.cStr());
    }
  } else {
    result = 0;
  }

  transport.close();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if ((argc == 2) &&
      ((std::string_view(argv[1]) == "-h") || (std::string_view(argv[1]) == "--help"))) {
    return usage(0);
  }
  if ((argc != 2) || std::string_view(argv[1]).starts_with("-")) {
    return usage(2);
  }

  // The volume a link such as /User leads to.
  char resolved[PATH_MAX];
  if (!realpath(argv[1], resolved)) {
    fprintf(stderr, "%s: %s does not exist.\n", kProgram, argv[1]);
    return 2;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  executor.spawn(check(executor, resolved, result));
  executor.run();
  return result;
}
