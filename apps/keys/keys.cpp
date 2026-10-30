/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   keys
 *   Desktop Key Utility
 **********************************************************/
#include <base/channel.h>
#include <base/error.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem/name.h>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>

// Lists, makes, removes and renames the SSH keys the key agent keeps. Adding a key from a file is
// ssh-add's. See services/keys.md#the-keys-command.
namespace {

using desktop::SystemCallError;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output,
          "usage: keys [list]\n"
          "       keys public NAME\n"
          "       keys generate NAME [ed25519 | ecdsa | ecdsa-p384 | ecdsa-p521 | rsa [BITS]]\n"
          "       keys remove NAME\n"
          "       keys rename NAME NEW-NAME\n"
          "  The key agent keeps the keys and signs with them, so no program holds one.\n"
          "  generate makes a key there, Ed25519 unless another type is named, and prints\n"
          "  its public half for a server's authorized_keys. Add a key from a file with\n"
          "  ssh-add.\n");
  return status;
}

const char *typeName(::KeyType type) {
  switch (type) {
  case ::KeyType::ED25519:
    return "ED25519";
  case ::KeyType::ECDSA_P256:
  case ::KeyType::ECDSA_P384:
  case ::KeyType::ECDSA_P521:
    return "ECDSA";
  case ::KeyType::RSA:
    return "RSA";
  }
  return "?";
}

std::optional<::KeyType> typeNamed(std::string_view name) {
  if (name == "ed25519") {
    return ::KeyType::ED25519;
  }
  if ((name == "ecdsa") || (name == "ecdsa-p256")) {
    return ::KeyType::ECDSA_P256;
  }
  if (name == "ecdsa-p384") {
    return ::KeyType::ECDSA_P384;
  }
  if (name == "ecdsa-p521") {
    return ::KeyType::ECDSA_P521;
  }
  if (name == "rsa") {
    return ::KeyType::RSA;
  }
  return std::nullopt;
}

// Why the agent refused, in a person's words.
int refused(const char *doing, std::string_view name, SystemCallError status) {
  const char *why = nullptr;
  switch (status) {
  case SystemCallError::kAccessDenied:
    why = "this program may not change the keys: it was not given keys:manage";
    break;
  case SystemCallError::kExists:
    why = "another key has that name";
    break;
  case SystemCallError::kNotFound:
    why = "there is no key of that name";
    break;
  case SystemCallError::kInvalid:
    why = "a name is 1 to 64 letters, digits and . _ - + @, not starting with . or -";
    break;
  default:
    break;
  }
  if (why) {
    fprintf(stderr, "keys: %s %.*s failed: %s.\n", doing, static_cast<int>(name.size()),
            name.data(), why);
  } else {
    fprintf(stderr, "keys: %s %.*s failed (%ld).\n", doing, static_cast<int>(name.size()),
            name.data(), static_cast<long>(status));
  }
  return 1;
}

int list(desktop::rpc::Keys::Client &keys) {
  auto answered = keys.listRequest().send().wait();
  if (!answered.ok()) {
    fprintf(stderr, "keys: asking the key agent failed (%ld).\n",
            static_cast<long>(answered.status()));
    return 1;
  }
  for (auto key : answered.results().getKeys()) {
    printf("%-24s %4u %-7s %s", key.getName().cStr(), key.getBits(), typeName(key.getType()),
           key.getFingerprint().cStr());
    if (key.getConfirm()) {
      printf("  asks each time");
    }
    if (key.getExpires()) {
      auto when = static_cast<time_t>(key.getExpires());
      char text[64] = {};
      strftime(text, sizeof(text), "%Y-%m-%d %H:%M", localtime(&when));
      printf("  until %s", text);
    }
    printf("\n");
  }
  return 0;
}

int show(desktop::rpc::Keys::Client &keys, std::string_view name) {
  auto answered = keys.listRequest().send().wait();
  if (!answered.ok()) {
    fprintf(stderr, "keys: asking the key agent failed (%ld).\n",
            static_cast<long>(answered.status()));
    return 1;
  }
  for (auto key : answered.results().getKeys()) {
    if (desktop::filesystem::sameName(key.getName().cStr(), name)) {
      printf("%s\n", key.getLine().cStr());
      return 0;
    }
  }
  return refused("showing", name, SystemCallError::kNotFound);
}

int generate(desktop::rpc::Keys::Client &keys, std::string_view name, ::KeyType type,
             uint32_t bits) {
  auto request = keys.generateRequest();
  request.setName(std::string(name));
  request.setType(type);
  request.setBits(bits);
  auto answered = request.send().wait();
  if (!answered.ok()) {
    return refused("making", name, answered.status());
  }
  printf("%s\n", answered.results().getKey().getLine().cStr());
  return 0;
}

int remove(desktop::rpc::Keys::Client &keys, std::string_view name) {
  auto request = keys.removeRequest();
  request.setName(std::string(name));
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("removing", name, answered.status());
}

int rename(desktop::rpc::Keys::Client &keys, std::string_view name, std::string_view to) {
  auto request = keys.renameRequest();
  request.setName(std::string(name));
  request.setTo(std::string(to));
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("renaming", name, answered.status());
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::string_view command = (argc > 1) ? argv[1] : "list";
  if ((command == "--help") || (command == "-h")) {
    return usage(0);
  }

  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    fprintf(stderr, "keys: opening the key agent failed (%ld).\n",
            static_cast<long>(opened.status()));
    return 1;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);

  if ((command == "list") && (argc <= 2)) {
    return list(keys);
  }
  if ((command == "public") && (argc == 3)) {
    return show(keys, argv[2]);
  }
  if ((command == "generate") && (argc >= 3) && (argc <= 5)) {
    auto type = (argc >= 4) ? typeNamed(argv[3]) : ::KeyType::ED25519;
    uint32_t bits = 0;
    if (argc == 5) {
      char *end = nullptr;
      bits = static_cast<uint32_t>(strtoul(argv[4], &end, 10));
      if (!type || (*type != ::KeyType::RSA) || !end || *end || !bits) {
        return usage(1);
      }
    }
    return type ? generate(keys, argv[2], *type, bits) : usage(1);
  }
  if ((command == "remove") && (argc == 3)) {
    return remove(keys, argv[2]);
  }
  if ((command == "rename") && (argc == 4)) {
    return rename(keys, argv[2], argv[3]);
  }
  return usage(1);
}
