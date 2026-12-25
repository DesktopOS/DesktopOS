/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a guest's programs may do on the host
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <algorithm>
#include <filesystem/view.h>
#include <network/hosts.h>
#include <settings/sandbox.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What a command a program in Linux has the host run with `desktop` may do: what the sandbox
// profile the person named gives, as far as the guest was given it too. Header-only, for `linux`
// and the host test. See services/vms.md#what-a-command-may-do.
namespace desktop::vms {

// What a guest was given of the host's.
struct Reach {
  // What a person knows the guest by.
  std::string guest;

  // The folders shared with it, and whether each may be changed.
  std::vector<std::pair<std::string, bool>> folders;

  // Whether it reaches the local network and the internet, or which hosts of the internet
  // otherwise.
  bool local = false;
  bool internet = false;
  std::vector<std::string> hosts;
};

// What of the host a command may see whatever the guest was given, as far as the profile shows it:
// the system and the settings. The rest is the person's own, in /User and /Volumes.
inline constexpr std::string_view kSystemFolders[] = {
    "/Desktop", "/dev", "/etc", "/User/Apps", "/User/Fonts", "/User/Settings",
};

// The hosts `use`, a `network:internet` entry, reaches that the guest does too, as `uses` entries.
inline void addHosts(std::string_view use, const Reach &reach, std::vector<std::string> &uses) {
  auto add = [&](std::string_view host) {
    auto entry = std::string(network::kHostUse) + std::string(host);
    if (!std::ranges::contains(uses, entry)) {
      uses.push_back(std::move(entry));
    }
  };
  if (!use.starts_with(network::kHostUse)) {
    for (const auto &host : reach.hosts) {
      add(host);
    }
    return;
  }
  auto named = use.substr(network::kHostUse.size());
  // One name, or every name under a domain, as holdsName has them, each within the other.
  auto within = [](std::string_view outer, std::string_view inner) {
    return (outer == inner) ||
           network::holdsName(outer,
                              inner.starts_with(network::kAnyUnder) ? inner.substr(1) : inner);
  };
  for (const auto &host : reach.hosts) {
    if (within(host, named)) {
      add(named);
    } else if (within(named, host)) {
      add(host);
    }
  }
}

// `profile` narrowed to what a guest given `reach` may have. The services left out would take a
// command further than its guest goes: another guest, whatever the network carries for its callers,
// and the authority `linux` itself was started with.
inline settings::sandbox::Profile bounded(settings::sandbox::Profile profile, const Reach &reach) {
  std::vector<std::string> uses;
  for (const auto &use : profile.uses) {
    std::string_view entry = use;
    auto name = entry.substr(0, entry.find(':'));
    if (name.contains('*') || (name == "vms") || name.starts_with("vms.") ||
        (entry == "loader:delegate") || (entry == "loader:profile")) {
      continue;
    }
    if (entry.starts_with("network:")) {
      if (entry == "network:local") {
        if (reach.local) {
          uses.push_back(use);
        }
      } else if ((entry == "network:internet") || entry.starts_with(network::kHostUse)) {
        if (reach.internet) {
          uses.push_back(use);
        } else {
          addHosts(entry, reach, uses);
        }
      }
      continue;
    }
    // What these do for a program reaches wherever they do.
    if (((name == "open") && !reach.internet) ||
        ((name == "smb") && !(reach.internet && reach.local))) {
      continue;
    }
    uses.push_back(use);
  }
  profile.uses = std::move(uses);

  filesystem::FileView shown;
  shown.full = !profile.view;
  for (const auto &[path, write] : profile.files) {
    shown.grants.push_back({.path = path, .write = write});
  }
  filesystem::FileView given;
  given.full = false;
  for (auto folder : kSystemFolders) {
    given.grants.push_back({.path = std::string(folder), .write = true});
  }
  for (const auto &[path, write] : reach.folders) {
    std::erase_if(given.grants,
                  [&](const auto &grant) { return filesystem::view::same(grant.path, path); });
    given.grants.push_back({.path = path, .write = write});
  }
  profile.view = true;
  profile.files.clear();
  for (const auto &grant : filesystem::view::intersect(shown, given).grants) {
    profile.files.emplace_back(grant.path, grant.write);
  }

  // A /tmp for this guest's commands alone, so that they reach no server on the host's loopback
  // and no other guest's commands (services/network.md#reach). One component of up to 64 bytes.
  constexpr size_t kMostGuest = 32;
  constexpr size_t kMostProfile = 28;
  auto named = profile.name.substr(0, kMostProfile) + " in " + reach.guest.substr(0, kMostGuest);
  std::ranges::replace(named, '/', '-');
  profile.temporary = std::move(named);
  return profile;
}
} // namespace desktop::vms
