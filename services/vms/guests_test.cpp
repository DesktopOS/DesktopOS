/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Isolated guests test
 *   Desktop VM Manager
 **********************************************************/
// The names of isolated guests and their environments, and the links they may open, on the build
// machine.
#include "guests.h"
#include "worker/links.h"

#include <applications/identity.h>
#include <cstdio>

namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

void names() {
  using namespace desktop::applications;
  check("a plain name", isGuestName("claude") && isGuestName("a") && isGuestName("7-zip.x_y"));
  check("a name of 32 characters and no more",
        isGuestName(std::string(32, 'a')) && !isGuestName(std::string(33, 'a')));
  for (const auto *name : {"", ".", "..", "-a", "_a", "Claude", "a b", "a/b", "a\nb", "\xc3\xa9"}) {
    check(name, !isGuestName(name));
  }
  check("Linux's identities", isLinux(kLinux) && isLinux("/User/Apps/Linux/Isolated/claude") &&
                                  !isLinux("/User/Apps/Linux/Isolated/") &&
                                  !isLinux("/User/Apps/Linux/Isolated/a/b") &&
                                  !isLinux("/User/Apps/Doom/Doom") && !isLinux("Settings"));
  check("what is answered about one is kept", keptFor("/User/Apps/Linux/Isolated/claude"));
}

void keys() {
  using desktop::vms::manager::environmentKey;
  check("a plain environment", environmentKey("debian:13") == "debian%3a13");
  check("a registry's", environmentKey("ghcr.io/a/b:1") == "ghcr.io%2fa%2fb%3a1");
  check("case is kept apart",
        environmentKey("a:X") == "a%3a%58" && environmentKey("a:x") == "a%3ax");
  check("no folder above", environmentKey("..") == "%2e." && environmentKey("../x") == "%2e.%2fx");
  check("no name", environmentKey("").empty() && environmentKey("a b").empty() &&
                       environmentKey("a\nb").empty() &&
                       environmentKey(std::string(201, 'a')).empty() &&
                       environmentKey(std::string(100, '/')).empty());
}

void tools() {
  using desktop::vms::manager::toolBundle;
  using desktop::vms::manager::toolProgram;
  check("a tool's program", toolProgram("Tool") == "/User/Apps/Tool/Tool");
  check("a program's tool", toolBundle("/User/Apps/Tool/Tool") == "Tool" &&
                                toolBundle("/user/apps/Tool/tool") == "tool");
  for (const auto *path :
       {"", "/", "Tool", "/Tool", "/User/Apps/Tool", "/User/Apps/Tool/Other", "/User/Apps/../..",
        "/User/Apps/./.", "/User/Apps//", "/Home/Tool/Tool", "/User/Apps/Linux/Isolated/claude"}) {
    check(path, toolBundle(path).empty());
  }
}

void links() {
  using desktop::vms::worker::linksTo;
  const std::vector<std::string> hosts = {"claude.ai", "*.example.com"};
  for (const auto *link :
       {"https://claude.ai", "https://claude.ai/login?x=1", "HTTP://Claude.AI/",
        "https://claude.ai:443/x", "https://a.example.com#x", "https://claude.ai?x"}) {
    check(link, linksTo(link, hosts));
  }
  for (const auto *link :
       {"", "claude.ai", "/User/Home/x.html", "file:///User/Home/x.html", "https://example.com",
        "https://claude.ai.evil.net/", "https://evil.net/claude.ai", "https://claude.ai@evil.net/",
        "https://evil.net\\@claude.ai/", "https://evil.net#claude.ai",
        "https://claude.ai:x@evil.net/", "mailto:a@claude.ai", "vscode://claude.ai/",
        "https://claude.ai/ x", "https://", "https:///x", "https://*.example.com/"}) {
    check(link, !linksTo(link, hosts));
  }
  check("nothing without hosts", !linksTo("https://claude.ai", {}));
}
} // namespace

int main() {
  names();
  keys();
  tools();
  links();
  if (failures) {
    return 1;
  }
  std::printf("Isolated guests are named one way, and open only their hosts\n");
  return 0;
}
