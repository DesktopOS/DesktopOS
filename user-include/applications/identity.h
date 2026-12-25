/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which programs are applications of their own
 **********************************************************/
#pragma once
#include <algorithm>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <stddef.h>
#include <string_view>

namespace desktop::applications {

// Where bundles are installed, which no file view lets be written. See
// library/loader.md#installed-bundles.
inline constexpr std::string_view kInstalledBundles = "/User/Apps";

// What a bundle declares, beside its program. An installed bundle has one.
inline constexpr std::string_view kBundleManifest = "Manifest.json";

// Where the system's programs are. A bundle named like any program in them is not installed, so a
// name means the same program everywhere. See library/loader.md#installed-bundles.
inline constexpr std::string_view kSystemPrograms[] = {"/Desktop/Apps", "/Desktop/Tools",
                                                       "/Desktop/Services"};

// The Linux component, named as an installed bundle's program would be, which the person's answers
// about Linux are kept for. It has no manifest and is not opened as a program. See
// services/policy.md#linux.
inline constexpr char kLinux[] = "/User/Apps/Linux/Linux";

// Its kernel, which is there where Linux is installed.
inline constexpr char kLinuxKernel[] = "/User/Apps/Linux/Kernel";

// An isolated Linux guest, named so too: this, then its name. What a person answers about one is
// kept for it alone. See services/vms.md#isolated-guests.
inline constexpr std::string_view kIsolatedLinux = "/User/Apps/Linux/Isolated/";

// Whether `name` may name an isolated guest: up to 32 lower-case letters, digits, dots, hyphens and
// underscores, the first a letter or digit, so that a guest is named one way everywhere.
constexpr bool isGuestName(std::string_view name) {
  auto plain = [](char c) { return ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')); };
  constexpr size_t kMostName = 32;
  return !name.empty() && (name.size() <= kMostName) && plain(name.front()) &&
         std::all_of(name.begin(), name.end(),
                     [&](char c) { return plain(c) || (c == '-') || (c == '_') || (c == '.'); });
}

// Whether `application` is Linux, as the guest every command shares or an isolated one.
inline bool isLinux(std::string_view application) {
  return filesystem::sameName(application, kLinux) ||
         (application.starts_with(kIsolatedLinux) &&
          isGuestName(application.substr(kIsolatedLinux.size())));
}

// Whether `application`, as the Loader names a program to its services (Provider.connect), has
// the shape of an application's identity: a program in the system, which it names by its catalog
// name, or one inside a bundle in /User/Apps. A program anywhere else is whatever was last written
// at its path, so what was kept for it would go to whatever replaced it. The shape is not enough on
// its own, since a bundle in /User/Apps is installed only with a manifest and a name of its own:
// whether a connected program is an application is Provider.connect's `kept`, which the Loader
// decides.
inline bool keptFor(std::string_view application) {
  if (application.empty()) {
    return false;
  }
  if (!application.starts_with('/')) {
    return true;
  }
  return filesystem::view::checkPath(application) &&
         (filesystem::view::components(application).size() >
          filesystem::view::components(kInstalledBundles).size() + 1) &&
         filesystem::view::holds(kInstalledBundles, application);
}
} // namespace desktop::applications
