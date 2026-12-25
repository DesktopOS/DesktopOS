/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sandbox profiles
 *   Desktop Settings Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <filesystem/name.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Sandbox profiles: named authorities a terminal runs its shell under and `sandbox` runs a command
// under, and `linux --desktop` what a program in Linux runs on the host, kept in the system.sandbox
// settings domain. Reading one gives the restriction a launch carries. Header-only, for the three.
// See library/loader.md#sandbox-profiles.
namespace desktop::settings::sandbox {

inline constexpr std::string_view kDomain = "system.sandbox";

// The profile that gives full access, which Terminal runs its shell under unless told otherwise.
inline constexpr std::string_view kFullAccess = "Full access";

// The services every restricted program here keeps, which a manifest leaves implied but a
// restriction must name: kBaseline in services/loader/manifest.h.
inline constexpr std::string_view kBaseline[] = {"logger", "vfs", "loader", "time"};

struct Profile {
  std::string name;

  // Full access, which restricts nothing. Everything below is then unused.
  bool full = false;

  // The services it keeps, baseline included, as a restriction names them.
  std::vector<std::string> uses;
  bool jit = false;

  // Whether `files` is its file view, rather than its launcher's: each grant's path and whether it
  // may be written.
  bool view = false;
  std::vector<std::pair<std::string, bool>> files;

  // The private /tmp it sees, named after the profile, or empty for its launcher's /tmp.
  std::string temporary;
};

// Reads the profile named `name`, matched ignoring case, from the settings. False, with `error`
// saying why, if the domain will not open or has no such profile.
//
// Full access needs no definition, and is what kFullAccess always names, so a program that cannot
// read the settings can still run something with it.
inline bool read(std::string_view name, Profile &profile, std::string &error) {
  if (filesystem::sameName(name, kFullAccess)) {
    profile = Profile{std::string(kFullAccess), true};
    return true;
  }

  Diagnostic diagnostic;
  auto store = domain::open(Roots{}, kDomain, diagnostic);
  if (!store) {
    error = "the profiles could not be read: " + diagnostic.format();
    return false;
  }

  const auto *profiles = store->get("profiles");
  if (!profiles || !profiles->isObject()) {
    error = "no profiles are defined";
    return false;
  }

  for (const auto &[named, value] : profiles->asObject()) {
    if (!filesystem::sameName(named, name) || !value.isObject()) {
      continue;
    }

    profile = Profile{};
    profile.name = named;
    for (auto service : kBaseline) {
      profile.uses.emplace_back(service);
    }

    // The schema has checked each member's type.
    for (const auto &[key, member] : value.asObject()) {
      if (key == "full") {
        profile.full = member.asBoolean();
      } else if (key == "jit") {
        profile.jit = member.asBoolean();
      } else if (key == "uses") {
        for (const auto &entry : member.asArray()) {
          profile.uses.push_back(entry.asString());
        }
      } else if (key == "files") {
        profile.view = true;
        for (const auto &[path, rights] : member.asObject()) {
          profile.files.emplace_back(path, rights.asString() == "write");
        }
      } else if (key == "temporary" && member.asBoolean()) {
        // A private /tmp's name is one component of up to 64 bytes.
        for (auto character : named) {
          profile.temporary += (character == '/') ? '-' : character;
        }
        profile.temporary.resize(std::min<size_t>(profile.temporary.size(), 64));
      }
    }
    return true;
  }

  error = "no profile is named \"" + std::string(name) + "\"";
  return false;
}

// Fills the Loader's Restriction (services/loader/loader.capnp) a launch under `profile` carries.
// Not for a profile with full access, which carries none.
template <typename Restriction> void describe(const Profile &profile, Restriction restriction) {
  auto uses = restriction.initUses(static_cast<unsigned>(profile.uses.size()));
  for (unsigned index = 0; index < uses.size(); ++index) {
    uses.set(index, profile.uses[index].c_str());
  }
  restriction.setJit(profile.jit);
  restriction.setView(profile.view);
  auto files = restriction.initFiles(static_cast<unsigned>(profile.files.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(profile.files[index].first.c_str());
    files[index].setWrite(profile.files[index].second);
  }
  restriction.setTemporary(profile.temporary.c_str());
  restriction.setBounds(true);
}
} // namespace desktop::settings::sandbox
