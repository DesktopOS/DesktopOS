/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel routes
 *   Desktop Network Service
 **********************************************************/
#include "routes.h"

#include <algorithm>

namespace desktop::network {
namespace {
// The shortest prefixes that name particular networks. The largest private IPv4 network is a /8,
// and the registries hand out IPv6 in pieces far smaller than a /16.
constexpr unsigned kSpecificIpv4 = 8;
constexpr unsigned kSpecificIpv6 = 16;

// The order `all` gives, in which every prefix of one family and length is a run sorted by address.
bool before(const Prefix &left, const Prefix &right) {
  if (left.address.ipv6 != right.address.ipv6) {
    return !left.address.ipv6;
  }
  if (left.length != right.length) {
    return left.length > right.length;
  }
  return left.address.bytes < right.address.bytes;
}
} // namespace

bool RouteTable::Route::specific() const {
  return prefix.length >= (prefix.address.ipv6 ? kSpecificIpv6 : kSpecificIpv4);
}

void RouteTable::replace(Tunnel *tunnel, const std::vector<Prefix> &prefixes) {
  std::vector<Prefix> wanted;
  for (const auto &prefix : prefixes) {
    wanted.push_back(prefix.network());
  }
  std::sort(wanted.begin(), wanted.end(), before);
  wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());

  // A route the tunnel keeps stays where it is, so a tunnel that names its routes again does not
  // lose one to another tunnel with the same prefix. The sort puts a new one after those it equals.
  std::erase_if(routes_, [&](const Route &route) {
    return (route.tunnel == tunnel) &&
           !std::binary_search(wanted.begin(), wanted.end(), route.prefix, before);
  });
  for (const auto &prefix : wanted) {
    auto held = std::any_of(routes_.begin(), routes_.end(), [&](const Route &route) {
      return (route.tunnel == tunnel) && (route.prefix == prefix);
    });
    if (!held) {
      routes_.push_back({prefix, tunnel});
    }
  }
  std::stable_sort(routes_.begin(), routes_.end(), [](const Route &left, const Route &right) {
    return before(left.prefix, right.prefix);
  });
}

const RouteTable::Route *RouteTable::find(const Address &destination) const {
  if (routes_.empty() || !tunnelable(destination)) {
    return nullptr;
  }

  // One run for each length, the longest first, in each of which the destination's own prefix of
  // that length is either found at once or missing.
  auto run = std::partition_point(routes_.begin(), routes_.end(), [&](const Route &route) {
    return destination.ipv6 && !route.prefix.address.ipv6;
  });
  while ((run != routes_.end()) && (run->prefix.address.ipv6 == destination.ipv6)) {
    auto length = run->prefix.length;
    auto sought = Prefix{destination, length}.network();
    auto at =
        std::lower_bound(run, routes_.end(), sought, [](const Route &route, const Prefix &prefix) {
          return before(route.prefix, prefix);
        });
    if ((at != routes_.end()) && (at->prefix == sought)) {
      return &*at;
    }
    run = std::partition_point(at, routes_.end(), [&](const Route &route) {
      return (route.prefix.address.ipv6 == destination.ipv6) && (route.prefix.length == length);
    });
  }
  return nullptr;
}

const RouteTable::Route *RouteTable::find(const Address &destination, const Tunnel *tunnel) const {
  if (!tunnelable(destination)) {
    return nullptr;
  }
  // Longest first.
  auto at = std::find_if(routes_.begin(), routes_.end(), [&](const Route &route) {
    return (route.tunnel == tunnel) && route.prefix.contains(destination);
  });
  return (at == routes_.end()) ? nullptr : &*at;
}

bool tunnelable(const Address &address) {
  const auto &bytes = address.bytes;
  if (!address.ipv6) {
    // This network, loopback, link-local, and from 224.0.0.0 multicast, reserved and broadcast.
    return bytes[0] && (bytes[0] != 127) && !((bytes[0] == 169) && (bytes[1] == 254)) &&
           (bytes[0] < 224);
  }
  // Link-local and multicast.
  if (((bytes[0] == 0xfe) && ((bytes[1] & 0xc0) == 0x80)) || (bytes[0] == 0xff)) {
    return false;
  }
  // ::/80, which holds the unspecified address, loopback and IPv4 addresses written as IPv6 ones.
  return !std::all_of(bytes.begin(), bytes.begin() + 10, [](uint8_t byte) { return !byte; });
}
} // namespace desktop::network
