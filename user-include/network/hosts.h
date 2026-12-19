/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Hosts a program may reach
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <algorithm>
#include <stddef.h>
#include <string_view>

// The hosts of `network:internet/<host>` uses, which let a program reach those hosts on the
// internet and no others. Shared by what checks and shows such uses, and by the network service,
// which holds programs to them. See services/network.md#hosts.
namespace desktop::network {

// What a use that names a host starts with.
inline constexpr std::string_view kHostUse = "network:internet/";

// What starts a host that stands for every name under a domain, but not for the domain itself.
inline constexpr std::string_view kAnyUnder = "*.";

// Whether `host` is one a use may name: an IPv4 address, a DNS name of two labels or more, or such
// a name after `*.`. In lower case and without a last dot, so that a host is written one way.
constexpr bool isHost(std::string_view host) {
  if (host.starts_with(kAnyUnder)) {
    host.remove_prefix(kAnyUnder.size());
  }
  if (host.empty() || (host.size() > 253)) {
    return false;
  }
  size_t labels = 0;
  while (true) {
    auto end = host.find('.');
    auto label = host.substr(0, end);
    if (label.empty() || (label.size() > 63) || label.starts_with('-') || label.ends_with('-') ||
        !std::all_of(label.begin(), label.end(), [](char c) {
          return ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) || (c == '-') ||
                 (c == '_');
        })) {
      return false;
    }
    ++labels;
    if (end == std::string_view::npos) {
      return labels >= 2;
    }
    host.remove_prefix(end + 1);
  }
}

// Whether `host`, as isHost has it, stands for `name`, in lower case and without a last dot.
constexpr bool holdsName(std::string_view host, std::string_view name) {
  if (!host.starts_with(kAnyUnder)) {
    return host == name;
  }
  auto under = host.substr(1);
  return (name.size() > under.size()) && name.ends_with(under);
}
} // namespace desktop::network
