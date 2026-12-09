/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   keys
 *   Desktop Key Utility
 **********************************************************/
#include <algorithm>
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
#include <termios.h>
#include <unistd.h>

// Lists, makes, removes and renames the SSH keys the key agent keeps, keeps and forgets its
// passwords, and lists and forgets applications' secrets and keys. Adding a key from a file is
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
          "       keys logins\n"
          "       keys keep-password PROTOCOL://USER@HOST[:PORT][/PATH]\n"
          "       keys forget-password PROTOCOL://USER@HOST[:PORT][/PATH]\n"
          "       keys secrets\n"
          "       keys forget-secret APPLICATION NAME\n"
          "       keys application-keys\n"
          "       keys forget-application-key APPLICATION KEY\n"
          "  The key agent keeps the keys and signs with them, so no program holds one.\n"
          "  generate makes a key there, Ed25519 unless another type is named, and prints\n"
          "  its public half for a server's authorized_keys. Add a key from a file with\n"
          "  ssh-add. keep-password reads the password from standard input, without\n"
          "  echoing it on a terminal, for Git's and curl's logins. secrets lists the\n"
          "  secrets applications keep there; once one is forgotten, what its application\n"
          "  encrypted with it cannot be read. application-keys lists the keys made for\n"
          "  applications alone, each with its public half.\n");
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
    why = "this program may not do that: it was not given keys:manage";
    break;
  case SystemCallError::kExists:
    why = "another key has that name";
    break;
  case SystemCallError::kNotFound:
    why = "there is none";
    break;
  case SystemCallError::kInvalid:
    why = "a key's name is 1 to 64 letters, digits and . _ - + @, not starting with . or -, and "
          "a password is a line of its own";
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

// A login as a URL names it: protocol://user@host[:port][/path], the user required.
struct Login {
  std::string protocol, host, path, username;
};
std::optional<Login> loginOf(std::string_view url) {
  auto scheme = url.find("://");
  if ((scheme == std::string_view::npos) || (scheme == 0)) {
    return std::nullopt;
  }
  Login login{std::string(url.substr(0, scheme))};
  auto rest = url.substr(scheme + 3);
  auto slash = rest.find('/');
  auto authority = rest.substr(0, slash);
  if (slash != std::string_view::npos) {
    login.path = rest.substr(slash + 1);
  }
  auto at = authority.rfind('@');
  if ((at == std::string_view::npos) || (at == 0) || (at + 1 == authority.size())) {
    return std::nullopt;
  }
  login.username = authority.substr(0, at);
  login.host = authority.substr(at + 1);
  return login;
}

int logins(desktop::rpc::Keys::Client &keys) {
  auto answered = keys.loginsRequest().send().wait();
  if (!answered.ok()) {
    return refused("listing", "the logins", answered.status());
  }
  for (auto login : answered.results().getLogins()) {
    printf("%s://%s@%s%s%s%s\n", login.getProtocol().cStr(), login.getUsername().cStr(),
           login.getHost().cStr(), login.getPath().size() ? "/" : "", login.getPath().cStr(),
           login.getSession() ? " (this session)" : "");
  }
  return 0;
}

int secrets(desktop::rpc::Keys::Client &keys) {
  auto answered = keys.secretsRequest().send().wait();
  if (!answered.ok()) {
    return refused("listing", "the secrets", answered.status());
  }
  for (auto secret : answered.results().getSecrets()) {
    auto when = static_cast<time_t>(secret.getAdded());
    char text[64] = {};
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M", localtime(&when));
    printf("%-40s %-24s %s\n", secret.getApplication().cStr(), secret.getName().cStr(), text);
  }
  return 0;
}

int forgetSecret(desktop::rpc::Keys::Client &keys, std::string_view application,
                 std::string_view name) {
  auto request = keys.forgetSecretRequest();
  request.setApplication(std::string(application));
  request.setName(std::string(name));
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("forgetting", "the secret", answered.status());
}

int applicationKeys(desktop::rpc::Keys::Client &keys) {
  auto answered = keys.applicationKeysRequest().send().wait();
  if (!answered.ok()) {
    return refused("listing", "the applications' keys", answered.status());
  }
  for (auto key : answered.results().getKeys()) {
    auto when = static_cast<time_t>(key.getAdded());
    char text[64] = {};
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M", localtime(&when));
    printf("%-40s %-12s %-7s %s ", key.getApplication().cStr(), key.getLabel().cStr(),
           (key.getType() == ::ApplicationKeyType::ED25519) ? "ED25519" : "X25519", text);
    for (auto byte : key.getKey()) {
      printf("%02x", byte);
    }
    printf("\n");
  }
  return 0;
}

int forgetApplicationKey(desktop::rpc::Keys::Client &keys, std::string_view application,
                         std::string_view key) {
  std::string bytes;
  for (size_t at = 0; at + 1 < key.size(); at += 2) {
    unsigned byte = 0;
    if (sscanf(std::string(key.substr(at, 2)).c_str(), "%2x", &byte) != 1) {
      return usage(1);
    }
    bytes += static_cast<char>(byte);
  }
  // An empty name would be this program itself.
  if (application.empty() || bytes.empty() || (key.size() % 2)) {
    return usage(1);
  }
  auto request = keys.removeApplicationKeyRequest();
  request.setApplication(std::string(application));
  request.setKey(
      capnp::Data::Reader(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("forgetting", "the key", answered.status());
}

// Reads one line from standard input, with echo off while a terminal is reading it.
std::string readPassword(const Login &login) {
  termios saved{};
  auto terminal = isatty(STDIN_FILENO) && !tcgetattr(STDIN_FILENO, &saved);
  if (terminal) {
    fprintf(stderr, "Password for %s at %s: ", login.username.c_str(), login.host.c_str());
    auto quiet = saved;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
  }
  std::string password;
  for (int character = 0; ((character = getchar()) != EOF) && (character != '\n');) {
    password += static_cast<char>(character);
  }
  if (terminal) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
    fprintf(stderr, "\n");
  }
  if (!password.empty() && (password.back() == '\r')) {
    password.pop_back();
  }
  return password;
}

int keepPassword(desktop::rpc::Keys::Client &keys, const Login &login) {
  auto password = readPassword(login);
  auto request = keys.keepPasswordRequest();
  request.setProtocol(login.protocol);
  request.setHost(login.host);
  request.setPath(login.path);
  request.setUsername(login.username);
  request.setPassword(password);
  std::fill(password.begin(), password.end(), '\0');
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("keeping", "the password", answered.status());
}

int forgetPassword(desktop::rpc::Keys::Client &keys, const Login &login) {
  auto request = keys.forgetPasswordRequest();
  request.setProtocol(login.protocol);
  request.setHost(login.host);
  request.setPath(login.path);
  request.setUsername(login.username);
  auto answered = request.send().wait();
  return answered.ok() ? 0 : refused("forgetting", "the password", answered.status());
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
  if ((command == "logins") && (argc == 2)) {
    return logins(keys);
  }
  if ((command == "secrets") && (argc == 2)) {
    return secrets(keys);
  }
  if ((command == "forget-secret") && (argc == 4)) {
    return forgetSecret(keys, argv[2], argv[3]);
  }
  if ((command == "application-keys") && (argc == 2)) {
    return applicationKeys(keys);
  }
  if ((command == "forget-application-key") && (argc == 4)) {
    return forgetApplicationKey(keys, argv[2], argv[3]);
  }
  if (((command == "keep-password") || (command == "forget-password")) && (argc == 3)) {
    auto login = loginOf(argv[2]);
    if (!login) {
      return usage(1);
    }
    return (command == "keep-password") ? keepPassword(keys, *login) : forgetPassword(keys, *login);
  }
  return usage(1);
}
