/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Links a guest given hosts may open
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <algorithm>
#include <network/hosts.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::vms::worker {

// Whether `link` is a web address at one of `hosts` (<network/hosts.h>), which a guest given those
// hosts and not the internet may have the host's browser open: an address anywhere else would carry
// what the guest can read out in it. One written in any but the plain way, as with a name and
// password or a backslash, is not, since a browser might find another host in it.
inline bool linksTo(std::string_view link, const std::vector<std::string> &hosts) {
  auto lower = [](std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](char c) {
      return ((c >= 'A') && (c <= 'Z')) ? static_cast<char>(c + ('a' - 'A')) : c;
    });
    return result;
  };
  if (std::ranges::any_of(link, [](char c) {
        return (static_cast<unsigned char>(c) <= ' ') || (c == '\\') || (c == 0x7f);
      })) {
    return false;
  }
  auto colon = link.find("://");
  if (colon == std::string_view::npos) {
    return false;
  }
  auto scheme = lower(link.substr(0, colon));
  if ((scheme != "http") && (scheme != "https")) {
    return false;
  }
  auto authority = link.substr(colon + 3);
  authority = authority.substr(0, authority.find_first_of("/?#"));
  auto name = lower(authority.substr(0, authority.find(':')));
  auto port = authority.substr(name.size());
  if (!port.empty()) {
    port.remove_prefix(1);
    if (!std::ranges::all_of(port, [](char c) { return (c >= '0') && (c <= '9'); })) {
      return false;
    }
  }
  return network::isHost(name) && !name.starts_with(network::kAnyUnder) &&
         std::ranges::any_of(hosts,
                             [&](const auto &host) { return network::holdsName(host, name); });
}
} // namespace desktop::vms::worker
