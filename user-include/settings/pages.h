/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's own pages
 *   Desktop Settings Library
 **********************************************************/
#pragma once
#include <array>
#include <settings/launching.h>
#include <settings/opening.h>
#include <string_view>

// The pages the Settings window shows beside the settings domains, which settings:<name> opens. The
// window builds its pages from these, and the Shell's launcher lists them under Settings, so a page
// is in both or neither. See apps/settings/README.md.
namespace desktop::settings::pages {

struct Page {
  std::string_view name;
  std::string_view heading;
  // The domain the page stands in for, which the launcher lists by that domain's title, or none.
  std::string_view replaces;
  // More words the launcher finds the page by; empty ones are unused.
  std::array<std::string_view, 2> keywords;
};

inline constexpr Page kAbout{"about", "About", {}, {"version", "system"}};
inline constexpr Page kDefaults{"defaults", "Default Apps", opening::kDomain, {}};
inline constexpr Page kDisplays{"displays", "Display", "system.display", {}};
inline constexpr Page kEncryption{"encryption", "Encryption", {}, {"password", "disk"}};
inline constexpr Page kLauncher{"launcher", "Launcher", launching::kDomain, {}};
inline constexpr Page kMedia{"media", "Media Extensions", "system.media", {}};
inline constexpr Page kMouse{"mouse", "Mouse", "system.mouse", {}};
inline constexpr Page kPrivacy{"privacy", "Privacy", {}, {"permissions", "revoke"}};
inline constexpr Page kRemoteLogin{"remote-login", "Remote Login", {}, {"ssh", "remote access"}};
inline constexpr Page kVpn{"vpn", "VPN", {}, {"tunnel", "virtual private network"}};

inline constexpr std::array kAll{kAbout, kDefaults, kDisplays, kEncryption,  kLauncher,
                                 kMedia, kMouse,    kPrivacy,  kRemoteLogin, kVpn};

} // namespace desktop::settings::pages
