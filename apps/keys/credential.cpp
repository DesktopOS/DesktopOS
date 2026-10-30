/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   git-credential-desktop
 *   Desktop Key Utility
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/error.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>

// Git's credential helper protocol over the passwords the key agent keeps, which Git starts as
// `git credential-desktop` and curl as itself: get answers the login kept for what it is given,
// store keeps one and erase forgets one. See services/keys.md#passwords.
namespace {

// What Git describes a login by, from the lines it writes: protocol, host, path and username, and
// for store, the password.
struct Login {
  std::string protocol;
  std::string host;
  std::string path;
  std::string username;
  std::string password;
};

// Reads key=value lines until an empty one or the end. A url= line gives the other fields as
// Git does, and fields given after it replace its parts.
Login read() {
  Login login;
  std::string line;
  while (std::getline(std::cin, line) && !line.empty()) {
    auto equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    auto key = std::string_view(line).substr(0, equals);
    auto value = line.substr(equals + 1);
    if (key == "protocol") {
      login.protocol = value;
    } else if (key == "host") {
      login.host = value;
    } else if (key == "path") {
      login.path = value;
    } else if (key == "username") {
      login.username = value;
    } else if (key == "password") {
      login.password = value;
    } else if (key == "url") {
      // scheme://[user@]host[:port][/path]
      auto scheme = value.find("://");
      if (scheme == std::string::npos) {
        continue;
      }
      login.protocol = value.substr(0, scheme);
      auto rest = value.substr(scheme + 3);
      auto slash = rest.find('/');
      auto authority = rest.substr(0, slash);
      if (slash != std::string::npos) {
        login.path = rest.substr(slash + 1);
      }
      auto at = authority.rfind('@');
      if (at != std::string::npos) {
        login.username = authority.substr(0, std::min(authority.find(':'), at));
        authority = authority.substr(at + 1);
      }
      login.host = authority;
    }
  }
  return login;
}

int usage() {
  fprintf(stderr, "usage: git-credential-desktop get|store|erase\n"
                  "  Git's credential helper over the key agent's passwords. Git starts it as\n"
                  "  credential.helper=desktop, giving the login on standard input.\n");
  return 1;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if (argc != 2) {
    return usage();
  }
  std::string_view action = argv[1];
  if ((action != "get") && (action != "store") && (action != "erase")) {
    return usage();
  }
  auto login = read();
  // Git asks for nothing it cannot name a host for, and a helper that cannot help says nothing.
  if (login.protocol.empty() || login.host.empty()) {
    return 0;
  }

  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    return 0;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);

  if (action == "get") {
    auto request = keys.passwordRequest();
    request.setProtocol(login.protocol);
    request.setHost(login.host);
    request.setPath(login.path);
    request.setUsername(login.username);
    auto answered = request.send().wait();
    if (answered.ok()) {
      printf("username=%s\npassword=%s\n", answered.results().getUsername().cStr(),
             answered.results().getPassword().cStr());
    }
    return 0;
  }
  if (action == "store") {
    if (login.username.empty() || login.password.empty()) {
      return 0;
    }
    auto request = keys.keepPasswordRequest();
    request.setProtocol(login.protocol);
    request.setHost(login.host);
    request.setPath(login.path);
    request.setUsername(login.username);
    request.setPassword(login.password);
    (void)request.send().wait();
    return 0;
  }
  auto request = keys.forgetPasswordRequest();
  request.setProtocol(login.protocol);
  request.setHost(login.host);
  request.setPath(login.path);
  request.setUsername(login.username);
  (void)request.send().wait();
  return 0;
}
