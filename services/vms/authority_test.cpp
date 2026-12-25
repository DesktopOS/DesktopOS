/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a guest's programs may do on the host, test
 *   Desktop VM Manager
 **********************************************************/
// A sandbox profile narrowed to what a guest was given, on the build machine.
#include "authority.h"

#include <cstdio>

namespace {
using desktop::settings::sandbox::Profile;
using desktop::vms::bounded;
using desktop::vms::Reach;
using Uses = std::vector<std::string>;
using Files = std::vector<std::pair<std::string, bool>>;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

Profile profile(Uses uses) {
  Profile made;
  made.name = "Agent";
  made.uses = std::move(uses);
  made.view = true;
  return made;
}

Uses usesOf(Uses uses, const Reach &reach) { return bounded(profile(std::move(uses)), reach).uses; }

void services() {
  Reach none{.guest = "claude"};
  Reach all{.guest = "Linux", .local = true, .internet = true};
  check("what reaches nothing is kept",
        usesOf({"logger", "vfs", "stats", "keys:ssh", "network"}, none) ==
            Uses{"logger", "vfs", "stats", "keys:ssh", "network"});
  check(
      "no network a guest was not given",
      usesOf({"network:internet", "network:local", "network:internet/example.com"}, none).empty());
  check("the network a guest has",
        usesOf({"network:internet", "network:local", "network:internet/example.com"}, all) ==
            Uses{"network:internet", "network:local", "network:internet/example.com"});
  check("nothing but destinations of the network",
        usesOf({"network:tunnel", "network:guests", "network:providers"}, all).empty());
  check("no other guest", usesOf({"vms", "vms.docker", "vms.guests"}, all).empty());
  check("no more authority than the profile's",
        usesOf({"loader", "loader:delegate", "loader:profile"}, all) == Uses{"loader"});
  check("no wildcard", usesOf({"driver.*"}, all).empty());
  check("nothing that reaches the network for its callers",
        usesOf({"open", "smb"}, none).empty() && (usesOf({"open", "smb"}, all).size() == 2));
}

void hosts() {
  Reach some{.guest = "claude", .hosts = {"api.example.com", "*.example.org"}};
  check("the internet is a guest's hosts",
        usesOf({"network:internet"}, some) ==
            Uses{"network:internet/api.example.com", "network:internet/*.example.org"});
  check("a host both have",
        usesOf({"network:internet/api.example.com", "network:internet/www.example.com"}, some) ==
            Uses{"network:internet/api.example.com"});
  check("a host under a guest's domain",
        usesOf({"network:internet/www.example.org", "network:internet/*.a.example.org",
                "network:internet/example.org"},
               some) ==
            Uses{"network:internet/www.example.org", "network:internet/*.a.example.org"});
  check("a guest's host under a domain", usesOf({"network:internet/*.example.com"}, some) ==
                                             Uses{"network:internet/api.example.com"});
}

void files() {
  Reach reach{.guest = "claude",
              .folders = {{"/User/Home/Projects/One", true}, {"/User/Fonts", false}}};
  auto files = [&](Files given) {
    auto asked = profile({});
    asked.files = std::move(given);
    return bounded(std::move(asked), reach).files;
  };
  check("the system's folders, as the profile has them",
        files({{"/Desktop", false}, {"/dev", true}, {"/User/Settings", false}}) ==
            Files{{"/Desktop", false}, {"/dev", true}, {"/User/Settings", false}});
  check("a folder that is not shared", files({{"/User/Home/Documents", true}}).empty());
  check("the shared part of a folder",
        files({{"/User/Home/Projects", true}}) == Files{{"/User/Home/Projects/One", true}});
  check("a shared folder the profile only reads",
        files({{"/User/Home", false}}) == Files{{"/User/Home/Projects/One", false}});
  check("a folder shared to read", files({{"/User/Fonts", true}}) == Files{{"/User/Fonts", false}});
  check("the guests' own state", files({{"/User/State", true}}).empty());

  auto unlimited = profile({});
  unlimited.view = false;
  auto all = bounded(std::move(unlimited), reach);
  desktop::filesystem::FileView view;
  view.full = false;
  for (const auto &[path, write] : all.files) {
    view.grants.push_back({.path = path, .write = write});
  }
  check("a profile that limits no files is limited to the guest's",
        all.view && desktop::filesystem::view::covered(view, "/User/Home/Projects/One/a") &&
            !desktop::filesystem::view::covered(view, "/User/Home/Projects") &&
            !desktop::filesystem::view::covered(view, "/User/State/Chromium") &&
            !desktop::filesystem::view::covered(view, "/Volumes/Other"));
}

void temporary() {
  auto named = [](std::string name, std::string guest) {
    auto asked = profile({});
    asked.name = std::move(name);
    return bounded(std::move(asked), Reach{.guest = std::move(guest)}).temporary;
  };
  check("a private /tmp for each guest", (named("Inspect", "claude") == "Inspect in claude") &&
                                             (named("Inspect", "Linux") == "Inspect in Linux"));
  check("a name a private /tmp may have",
        desktop::filesystem::view::checkTemporary(named("a/b", "c")) &&
            desktop::filesystem::view::checkTemporary(
                named(std::string(100, 'a'), std::string(100, 'b'))));
}
} // namespace

int main() {
  services();
  hosts();
  files();
  temporary();
  if (failures) {
    std::printf("%d checks failed.\n", failures);
    return 1;
  }
  std::printf("Commands for Linux are narrowed to what it was given.\n");
  return 0;
}
