/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lock
 *   Desktop System Utilities
 **********************************************************/
#include "../../services/lock/slots.h"

#include <algorithm>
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
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Locks the session and sets the person's password through the Lock service, which asks for it on
// the trusted path. Unlocks an encrypted volume, turns its encryption on and off and gives it a new
// key, with its password or recovery key read from standard input: the key area's slots hold the
// volume's keys, which the VFS passes to the volume's file system, and a conversion goes on in the
// background. See services/lock.md and services/storage.md#encryption.
namespace {

namespace lock = desktop::lock;
using desktop::SystemCallError;

constexpr const char *kProgram = "lock";

enum class Command { kLock, kPassword, kUnlock, kStatus, kEncrypt, kDecrypt, kRekey };

struct Options {
  Command command = Command::kLock;
  bool recovery = false;
  std::string target;
};

const char *why(SystemCallError status) {
  switch (status) {
  case SystemCallError::kAccessDenied:
    return "this program was not given vfs:unlock; run it from the launcher's Run row";
  case SystemCallError::kNotFound:
    return "nothing is mounted there";
  case SystemCallError::kNoCall:
    return "its format does not encrypt";
  case SystemCallError::kBusy:
    return "it is being converted already";
  case SystemCallError::kInvalid:
    return "it is locked, read-only or holds snapshots";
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
  case SystemCallError::kSuccess:
    result = 0;
    if (password) {
      printf("The password is set.\n");
    }
    break;
  case SystemCallError::kCanceled:
    fprintf(stderr, "%s: the password was not changed.\n", kProgram);
    break;
  case SystemCallError::kBusy:
    fprintf(stderr, "%s: the screen is asking something else; try again once it is answered.\n",
            kProgram);
    break;
  case SystemCallError::kNotFound:
    fprintf(stderr, "%s: there is no user volume to keep a password on.\n", kProgram);
    break;
  default:
    fprintf(stderr, "%s: the Lock service refused (%ld).\n", kProgram, static_cast<long>(status));
    break;
  }
  transport.close();
  executor.stop();
}

// How a volume is encrypted, as Vfs.encryption answers.
struct State {
  uint16_t key = 0;
  bool converting = false;
  uint16_t from = 0;
  uint64_t done = 0;
  uint64_t total = 0;
  std::string stopped;
};

// The commands that go through the namespace, on one connection to it.
class Volumes {
public:
  explicit Volumes(desktop::rpc::Vfs::Client &vfs) : vfs_(vfs) {}

  // Whether something is mounted at `target`, and whether it is locked and the user volume.
  desktop::base::Async<bool> find(const std::string &target, bool &locked, bool &user) {
    auto mounts = co_await vfs_.mountsRequest().send();
    if (mounts.ok()) {
      for (auto mount : mounts.results().getMounts()) {
        if (target == mount.getTarget().cStr()) {
          locked = mount.getLocked();
          user = mount.getUser();
          co_return true;
        }
      }
    }
    co_return false;
  }

  desktop::base::Async<SystemCallError> state(const std::string &target, State &into) {
    auto request = vfs_.encryptionRequest();
    request.setTarget(target.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    auto results = answer.results();
    into = {results.getKey(),  results.getConverting(), results.getFrom(),
            results.getDone(), results.getTotal(),      results.getStopped().cStr()};
    co_return SystemCallError::kSuccess;
  }

  desktop::base::Async<SystemCallError> area(const std::string &target,
                                             std::vector<uint8_t> &into) {
    auto request = vfs_.keyAreaRequest();
    request.setTarget(target.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    auto held = answer.results().getArea();
    into.assign(held.begin(), held.end());
    co_return SystemCallError::kSuccess;
  }

  desktop::base::Async<SystemCallError> setArea(const std::string &target,
                                                const std::vector<uint8_t> &area) {
    auto request = vfs_.setKeyAreaRequest();
    request.setTarget(target.c_str());
    request.setArea(capnp::Data::Reader(area.data(), area.size()));
    co_return (co_await request.send()).status();
  }

  desktop::base::Async<SystemCallError> unlock(const std::string &target,
                                               const lock::VolumeKey &key) {
    auto request = vfs_.unlockRequest();
    request.setTarget(target.c_str());
    request.setGeneration(key.generation);
    request.setKey(capnp::Data::Reader(key.key.data(), key.key.size()));
    co_return (co_await request.send()).status();
  }

  desktop::base::Async<SystemCallError> convert(const std::string &target, uint16_t generation,
                                                const lock::Secret &key) {
    auto request = vfs_.convertRequest();
    request.setTarget(target.c_str());
    request.setGeneration(generation);
    request.setKey(capnp::Data::Reader(key.data(), key.size()));
    co_return (co_await request.send()).status();
  }

  // Drops the volume slots of generations below the lowest the volume is under, which nothing on
  // it needs any longer: what a conversion to a new key left. A volume in the clear keeps them,
  // since a conversion just starting may be under a newer one than the volume yet says, and they
  // open nothing on it. See services/storage.md#converting.
  desktop::base::Async<bool> prune(const std::string &target) {
    State state;
    std::vector<uint8_t> area;
    if (((co_await this->area(target, area)) != SystemCallError::kSuccess) ||
        ((co_await this->state(target, state)) != SystemCallError::kSuccess)) {
      co_return false;
    }
    auto lowest = lock::neededFrom(state.key, state.converting, state.from);
    auto generations = lock::volumeGenerations(area);
    if (!lowest || generations.empty() || (generations.front() >= lowest)) {
      co_return true;
    }

    std::vector<uint8_t> pruned;
    if (!lock::dropVolumeKeys(area, lowest, pruned) ||
        ((co_await setArea(target, pruned)) != SystemCallError::kSuccess)) {
      co_return false;
    }
    printf("The keys %s no longer uses are gone from its key area.\n", target.c_str());
    co_return true;
  }

private:
  desktop::rpc::Vfs::Client &vfs_;
};

// Reads the password or the recovery key from standard input and opens the key area's wrapping key
// with it. False, having said why, if it does not.
bool openWrapping(const std::vector<uint8_t> &area, const std::string &target, bool recovery,
                  lock::Secret &wrapping) {
  std::string secret;
  auto prompt = std::string(recovery ? "Recovery key for " : "Password for ") + target + ": ";
  if (!lock::readSecret(prompt.c_str(), secret)) {
    fprintf(stderr, "%s: no %s was given.\n", kProgram, recovery ? "recovery key" : "password");
    return false;
  }

  auto how = recovery ? lock::openRecovery(area, secret, wrapping)
                      : lock::openPassword(area, secret, wrapping);
  std::fill(secret.begin(), secret.end(), '\0');
  switch (how) {
  case lock::Opened::kOpened:
    return true;
  case lock::Opened::kRefused:
    fprintf(stderr, "%s: that %s does not unlock %s.\n", kProgram,
            recovery ? "recovery key" : "password", target.c_str());
    break;
  case lock::Opened::kNoSlot:
    fprintf(stderr, "%s: %s has no %s slot this can read.\n", kProgram, target.c_str(),
            recovery ? "recovery key" : "password");
    break;
  case lock::Opened::kFailed:
    fprintf(stderr, "%s: the keys of %s could not be read.\n", kProgram, target.c_str());
    break;
  case lock::Opened::kSealed:
    fprintf(stderr,
            "%s: the password of %s is sealed to this machine's TPM, which only the Lock service "
            "reaches; give its recovery key with --recovery, or use the Settings window.\n",
            kProgram, target.c_str());
    break;
  }
  return false;
}

// What a conversion from one generation to another does, as status says it.
const char *converting(uint16_t from, uint16_t to) {
  return !from ? "being encrypted" : !to ? "being decrypted" : "being given a new key";
}

desktop::base::Async<int> unlock(Volumes &volumes, const Options &options) {
  const auto &target = options.target;
  auto locked = false;
  auto user = false;
  auto mounted = co_await volumes.find(target, locked, user);
  if (!mounted || !locked) {
    fprintf(stderr, mounted ? "%s: %s is not locked.\n" : "%s: nothing is mounted at %s.\n",
            kProgram, target.c_str());
    co_return mounted ? 0 : 1;
  }

  std::vector<uint8_t> area;
  if (auto status = co_await volumes.area(target, area); status != SystemCallError::kSuccess) {
    fprintf(stderr, "%s: reading the keys of %s failed: %s.\n", kProgram, target.c_str(),
            why(status));
    co_return 1;
  }

  lock::Secret wrapping;
  std::vector<lock::VolumeKey> keys;
  if (!openWrapping(area, target, options.recovery, wrapping)) {
    co_return 1;
  }
  if (lock::volumeKeys(area, wrapping, keys) != lock::Opened::kOpened) {
    fprintf(stderr, "%s: the keys of %s could not be read.\n", kProgram, target.c_str());
    co_return 1;
  }

  // Oldest generation first, so the one that opens the volume comes last.
  for (const auto &key : keys) {
    if (auto status = co_await volumes.unlock(target, key); status != SystemCallError::kSuccess) {
      fprintf(stderr, "%s: %s did not take its key: %s.\n", kProgram, target.c_str(), why(status));
      co_return 1;
    }
  }

  printf("%s is unlocked.\n", target.c_str());

  // The user volume is at /User once it is unlocked.
  (void)co_await volumes.prune(user ? "/User" : target);
  co_return 0;
}

desktop::base::Async<int> status(Volumes &volumes, desktop::rpc::Vfs::Client &vfs,
                                 const Options &options) {
  std::vector<std::pair<std::string, bool>> targets;
  auto mounts = co_await vfs.mountsRequest().send();
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      if (options.target.empty() || (options.target == mount.getTarget().cStr())) {
        targets.emplace_back(mount.getTarget().cStr(), mount.getLocked());
      }
    }
  }
  if (targets.empty() && !options.target.empty()) {
    fprintf(stderr, "%s: nothing is mounted at %s.\n", kProgram, options.target.c_str());
    co_return 1;
  }

  for (const auto &[target, locked] : targets) {
    State state;
    auto answer = co_await volumes.state(target, state);
    if (answer == SystemCallError::kNoCall) {
      if (!options.target.empty()) {
        printf("%s cannot be encrypted.\n", target.c_str());
      }
      continue;
    }
    if (answer != SystemCallError::kSuccess) {
      fprintf(stderr, "%s: asking about %s failed: %s.\n", kProgram, target.c_str(), why(answer));
      continue;
    }

    // Whether its password needs this machine's TPM, which its key area says in the clear.
    std::vector<uint8_t> area;
    auto sealed = (co_await volumes.area(target, area) == SystemCallError::kSuccess) &&
                  lock::sealedToTpm(area);
    if (locked) {
      printf("%s is locked.\n", target.c_str());
    } else if (state.converting) {
      printf("%s is %s: %llu of %llu objects gone over.%s%s\n", target.c_str(),
             converting(state.from, state.key), static_cast<unsigned long long>(state.done),
             static_cast<unsigned long long>(state.total),
             state.stopped.empty() ? "" : " It has stopped: ", state.stopped.c_str());
    } else if (state.key) {
      printf("%s is encrypted.\n", target.c_str());
    } else {
      printf("%s is in the clear.\n", target.c_str());
    }
    if (sealed) {
      printf("  Its password is sealed to this machine's TPM.\n");
    }

    // What a conversion that finished left in the key area goes, as unlocking it would.
    if (!locked && !state.converting) {
      (void)co_await volumes.prune(target);
    }
  }
  co_return 0;
}

// encrypt, decrypt and rekey: the key area given a slot for a new generation, under the key its
// password slot wraps, or for a volume with no password slot yet, a new password and recovery key
// read from standard input; then the conversion, which goes on in the background.
desktop::base::Async<int> convert(Volumes &volumes, const Options &options) {
  const auto &target = options.target;
  auto locked = false;
  auto user = false;
  if (!co_await volumes.find(target, locked, user)) {
    fprintf(stderr, "%s: nothing is mounted at %s.\n", kProgram, target.c_str());
    co_return 1;
  }
  if (locked) {
    fprintf(stderr, "%s: %s is locked; unlock it first.\n", kProgram, target.c_str());
    co_return 1;
  }

  State state;
  if (auto answer = co_await volumes.state(target, state); answer != SystemCallError::kSuccess) {
    fprintf(stderr, "%s: %s cannot be converted: %s.\n", kProgram, target.c_str(), why(answer));
    co_return 1;
  }
  if (state.converting) {
    fprintf(stderr, "%s: %s is %s already; `lock status %s` says how far it has got.\n", kProgram,
            target.c_str(), converting(state.from, state.key), target.c_str());
    co_return 1;
  }
  auto encrypting = options.command == Command::kEncrypt;
  if (encrypting != !state.key) {
    fprintf(stderr, encrypting ? "%s: %s is encrypted already.\n" : "%s: %s is in the clear.\n",
            kProgram, target.c_str());
    co_return encrypting ? 0 : 1;
  }

  // What an earlier conversion left goes first. A volume never encrypted, and with no password,
  // has a key area of nothing, which reads as none.
  (void)co_await volumes.prune(target);
  std::vector<uint8_t> area;
  if (auto answer = co_await volumes.area(target, area);
      (answer != SystemCallError::kSuccess) &&
      ((answer != SystemCallError::kNoCall) || !encrypting)) {
    fprintf(stderr, "%s: reading the keys of %s failed: %s.\n", kProgram, target.c_str(),
            why(answer));
    co_return 1;
  }

  // The key the slots wrap. The user volume's password is the person's, which the Lock service
  // sets; another volume's first is set here.
  lock::Secret wrapping;
  std::string recovery;
  if (lock::hasPassword(area)) {
    if (!openWrapping(area, target, options.recovery, wrapping)) {
      co_return 1;
    }
  } else if (user) {
    fprintf(stderr, "%s: %s has no password yet; set one with `lock password` first.\n", kProgram,
            target.c_str());
    co_return 1;
  } else if (encrypting) {
    std::string password;
    std::string again;
    auto given = lock::readSecret("New password: ", password) && !password.empty();
    auto same =
        given && (!isatty(STDIN_FILENO) ||
                  (lock::readSecret("The same password again: ", again) && (again == password)));
    auto made = same && lock::makeRecord(password, {}, area, wrapping, recovery);
    std::fill(password.begin(), password.end(), '\0');
    std::fill(again.begin(), again.end(), '\0');
    if (!made) {
      fprintf(stderr,
              given ? "%s: the two passwords differ, or its keys could not be made; nothing "
                      "changed.\n"
                    : "%s: a volume is encrypted under a password, and none was given.\n",
              kProgram);
      co_return 1;
    }
  } else {
    fprintf(stderr, "%s: %s has no password slot.\n", kProgram, target.c_str());
    co_return 1;
  }

  // A new generation past every one the key area has a slot for, written there before the volume
  // is given it, so a stop part way leaves the volume under keys the area holds.
  uint16_t generation = 0;
  lock::Secret key;
  if (options.command != Command::kDecrypt) {
    auto generations = lock::volumeGenerations(area);
    generation = static_cast<uint16_t>(
        std::max<uint16_t>(state.key, generations.empty() ? 0 : generations.back()) + 1);
    std::vector<uint8_t> added;
    if (!lock::addVolumeKey(area, wrapping, generation, added, key)) {
      fprintf(stderr, "%s: a key for %s could not be made.\n", kProgram, target.c_str());
      co_return 1;
    }
    if (auto answer = co_await volumes.setArea(target, added);
        answer != SystemCallError::kSuccess) {
      fprintf(stderr, "%s: the keys of %s could not be written: %s.\n", kProgram, target.c_str(),
              why(answer));
      co_return 1;
    }
  }

  if (auto answer = co_await volumes.convert(target, generation, key);
      answer != SystemCallError::kSuccess) {
    fprintf(stderr, "%s: %s could not be converted: %s.\n", kProgram, target.c_str(), why(answer));
    co_return 1;
  }

  printf("%s is %s, which goes on in the background; `lock status %s` says how far it has "
         "got.\n",
         target.c_str(), converting(state.key, generation), target.c_str());
  if (!recovery.empty()) {
    printf("Its recovery key, which unlocks it if the password is lost, is\n  %s\n",
           recovery.c_str());
  }
  co_return 0;
}

desktop::base::Task volumes(desktop::base::Executor &executor, const Options &options,
                            int &result) {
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
  Volumes volumes(vfs);
  switch (options.command) {
  case Command::kUnlock:
    result = co_await unlock(volumes, options);
    break;
  case Command::kStatus:
    result = co_await status(volumes, vfs, options);
    break;
  default:
    result = co_await convert(volumes, options);
    break;
  }
  transport.close();
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: lock\n"
               "       lock password\n"
               "       lock status [VOLUME]\n"
               "       lock unlock|encrypt|decrypt|rekey [--recovery] VOLUME\n"
               "With no command, locks the session, as Super+L does.\n"
               "  password  sets or changes your password, which the screen asks for\n"
               "  status    says how each volume, or VOLUME, is encrypted, and how far a\n"
               "            conversion has got\n"
               "  unlock    unlocks an encrypted volume\n"
               "  encrypt   encrypts a volume in place, in the background, under its password,\n"
               "            or for a volume with none, a new one and a recovery key\n"
               "  decrypt   decrypts a volume in place, in the background\n"
               "  rekey     rewrites a volume in place under a new key, in the background, after\n"
               "            its password or recovery key may have leaked\n"
               "VOLUME is where the volume is mounted, such as /Volumes/Backup. Its password, or\n"
               "with --recovery its recovery key, is read from standard input.\n");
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

  Options options;
  std::string_view command = argv[1];
  if (command == "unlock") {
    options.command = Command::kUnlock;
  } else if (command == "status") {
    options.command = Command::kStatus;
  } else if (command == "encrypt") {
    options.command = Command::kEncrypt;
  } else if (command == "decrypt") {
    options.command = Command::kDecrypt;
  } else if (command == "rekey") {
    options.command = Command::kRekey;
  } else {
    fprintf(stderr, "%s: %s is not a command.\n", kProgram, argv[1]);
    return usage(1);
  }

  for (int index = 2; index < argc; ++index) {
    std::string_view argument = argv[index];
    if ((argument == "--recovery") && (options.command != Command::kStatus)) {
      options.recovery = true;
    } else if (!argument.starts_with("-") && options.target.empty()) {
      options.target = argument;
    } else {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    }
  }
  if (options.target.empty() && (options.command != Command::kStatus)) {
    return usage(1);
  }

  executor.spawn(volumes(executor, options, result));
  executor.run();
  return result;
}
