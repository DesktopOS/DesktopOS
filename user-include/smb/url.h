/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   smb:// URLs
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <stdint.h>
#include <string>
#include <string_view>

// smb://[DOMAIN;][USER@]HOST[:PORT][/SHARE[/PATH]], as macOS, GNOME and KDE write a share, with
// an IPv6 address in brackets and percent-escapes decoded. Free of the executor, so the build
// machine tests it.
namespace desktop::smb {

inline constexpr uint16_t kDefaultPort = 445;

struct Location {
  std::string domain;
  std::string user;
  std::string host;
  uint16_t port = kDefaultPort;
  std::string share;
  // Within the share, with '/' between names and none leading or trailing; empty for its root.
  std::string path;

  // The host as the key agent keeps a login for it: with the port when it is not the usual one,
  // as Git's credential protocol names a host.
  std::string loginHost() const;

  // The user name as the key agent keeps it: DOMAIN\USER, or USER alone.
  std::string loginUser() const;

  // The URL that parses back to this: smb://[DOMAIN;][USER@]HOST[:PORT][/SHARE[/PATH]], with the
  // port only when it is not the usual one and percent-escapes for what would end a part.
  std::string url() const;
};

// False if `url` is not an smb:// URL naming a host.
bool parse(std::string_view url, Location &into);
} // namespace desktop::smb
