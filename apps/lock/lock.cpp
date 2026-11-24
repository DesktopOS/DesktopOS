/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lock
 *   Desktop System Utilities
 **********************************************************/
#include "../../services/lock/slots.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstring>
#include <lock.capnp.h>
#include <lock.rpc.h>
#include <string>
#include <string_view>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Locks the session, sets the person's password through the Lock service, which asks for it on the
// trusted path, and unlocks an encrypted volume with its password or recovery key, read from
// standard input: the key area's slots give the volume's keys, which the VFS passes to the
// volume's file system. See services/lock.md and services/storage.md#encryption.
namespace {

namespace lock = desktop::lock;

constexpr const char *kProgram = "lock";

struct Options {
  bool recovery = false;
  std::string target;
};

const char *why(desktop::SystemCallError status) {
  switch (status) {
  case desktop::SystemCallError::kAccessDenied:
    return "this program was not given vfs:unlock; run it from the launcher's Run row";
  case desktop::SystemCallError::kNotFound:
    return "nothing is mounted there";
  case desktop::SystemCallError::kNoCall:
    return "it is not encrypted";
  default:
    return "the request failed";
  }
}

// `lock` and `lock password`, which the Lock service carries out.
desktop::base::Task ask(desktop::base::Executor &executor, bool password, int &result) {
  result = 1;
  auto opened = co_await desktop::base::openService(executor, "lock");
  if (!opened.ok()) {
    fprintf(stderr, "%s: could not reach the Lock service (%ld).\n", kProgram,
            static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Lock::kInterfaceId);
  desktop::rpc::Lock::Client service(transport);
  transport.start();
  auto status = password ? (co_await service.setPasswordRequest().send()).status()
                         : (co_await service.lockRequest().send()).status();
  switch (status) {
  case desktop::SystemCallError::kSuccess:
    result = 0;
    if (password) {
      printf("The password is set.\n");
    }
    break;
  case desktop::SystemCallError::kCanceled:
    fprintf(stderr, "%s: the password was not changed.\n", kProgram);
    break;
  case desktop::SystemCallError::kBusy:
    fprintf(stderr, "%s: the screen is asking something else; try again once it is answered.\n",
            kProgram);
    break;
  case desktop::SystemCallError::kNotFound:
    fprintf(stderr, "%s: there is no user volume to keep a password on.\n", kProgram);
    break;
  default:
    fprintf(stderr, "%s: the Lock service refused (%ld).\n", kProgram, static_cast<long>(status));
    break;
  }
  transport.close();
  executor.stop();
}

desktop::base::Task unlock(desktop::base::Executor &executor, const Options &options, int &result) {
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
  const auto *target = options.target.c_str();

  // Whether there is anything to unlock, before asking for a secret.
  auto mounts = co_await vfs.mountsRequest().send();
  auto mounted = false;
  auto locked = false;
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      if (options.target == mount.getTarget().cStr()) {
        mounted = true;
        locked = mount.getLocked();
      }
    }
  }
  if (!mounted || !locked) {
    fprintf(stderr, mounted ? "%s: %s is not locked.\n" : "%s: nothing is mounted at %s.\n",
            kProgram, target);
    result = mounted ? 0 : 1;
    transport.close();
    executor.stop();
    co_return;
  }

  auto request = vfs.keyAreaRequest();
  request.setTarget(target);
  auto area = co_await request.send();
  if (!area.ok()) {
    fprintf(stderr, "%s: reading the keys of %s failed: %s.\n", kProgram, target,
            why(area.status()));
    transport.close();
    executor.stop();
    co_return;
  }
  auto held = area.results().getArea();
  std::vector<uint8_t> keys(held.begin(), held.end());

  std::string secret;
  auto prompt =
      std::string(options.recovery ? "Recovery key for " : "Password for ") + target + ": ";
  if (!lock::readSecret(prompt.c_str(), secret)) {
    fprintf(stderr, "%s: no %s was given.\n", kProgram,
            options.recovery ? "recovery key" : "password");
    transport.close();
    executor.stop();
    co_return;
  }

  std::vector<lock::VolumeKey> volumeKeys;
  auto how = options.recovery ? lock::openWithRecovery(keys, secret, volumeKeys)
                              : lock::openWithPassword(keys, secret, volumeKeys);
  std::fill(secret.begin(), secret.end(), '\0');
  switch (how) {
  case lock::Opened::kOpened:
    break;
  case lock::Opened::kRefused:
    fprintf(stderr, "%s: that %s does not unlock %s.\n", kProgram,
            options.recovery ? "recovery key" : "password", target);
    break;
  case lock::Opened::kNoSlot:
    fprintf(stderr, "%s: %s has no %s slot this can read.\n", kProgram, target,
            options.recovery ? "recovery key" : "password");
    break;
  case lock::Opened::kFailed:
    fprintf(stderr, "%s: the keys of %s could not be read.\n", kProgram, target);
    break;
  }
  if (how != lock::Opened::kOpened) {
    transport.close();
    executor.stop();
    co_return;
  }

  // Oldest generation first, so the one that opens the volume comes last.
  for (const auto &volumeKey : volumeKeys) {
    auto given = vfs.unlockRequest();
    given.setTarget(target);
    given.setGeneration(volumeKey.generation);
    given.setKey(capnp::Data::Reader(volumeKey.key.data(), volumeKey.key.size()));
    auto answer = co_await given.send();
    if (!answer.ok()) {
      fprintf(stderr, "%s: %s did not take its key: %s.\n", kProgram, target, why(answer.status()));
      transport.close();
      executor.stop();
      co_return;
    }
  }

  printf("%s is unlocked.\n", target);
  result = 0;
  transport.close();
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: lock\n"
               "       lock password\n"
               "       lock unlock [--recovery] VOLUME\n"
               "With no command, locks the session, as Super+L does.\n"
               "  password  sets or changes your password, which the screen asks for\n"
               "  unlock    unlocks an encrypted volume, VOLUME being where it is mounted, such\n"
               "            as /Volumes/Data, with its password, or with --recovery its recovery\n"
               "            key, read from standard input\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if ((argc >= 2) &&
      ((std::string_view(argv[1]) == "-h") || (std::string_view(argv[1]) == "--help"))) {
    return usage(0);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  if ((argc == 1) || ((argc == 2) && (std::string_view(argv[1]) == "password"))) {
    executor.spawn(ask(executor, argc == 2, result));
    executor.run();
    return result;
  }
  if (std::string_view(argv[1]) != "unlock") {
    fprintf(stderr, "%s: %s is not a command.\n", kProgram, argv[1]);
    return usage(1);
  }

  Options options;
  for (int index = 2; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--recovery") {
      options.recovery = true;
    } else if (!argument.starts_with("-") && options.target.empty()) {
      options.target = argument;
    } else {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    }
  }
  if (options.target.empty()) {
    return usage(1);
  }

  executor.spawn(unlock(executor, options, result));
  executor.run();
  return result;
}
