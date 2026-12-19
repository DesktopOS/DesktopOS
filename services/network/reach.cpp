/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network reach
 *   Desktop Network Service
 **********************************************************/
#include "reach.h"

#include <algorithm>
#include <network/hosts.h>

namespace desktop::network {
namespace {
Address ipv4(uint8_t a, uint8_t b = 0, uint8_t c = 0, uint8_t d = 0) {
  Address address;
  address.bytes[0] = a;
  address.bytes[1] = b;
  address.bytes[2] = c;
  address.bytes[3] = d;
  return address;
}

Address ipv6(uint16_t first, uint16_t second = 0) {
  Address address;
  address.ipv6 = true;
  address.bytes[0] = static_cast<uint8_t>(first >> 8);
  address.bytes[1] = static_cast<uint8_t>(first);
  address.bytes[2] = static_cast<uint8_t>(second >> 8);
  address.bytes[3] = static_cast<uint8_t>(second);
  return address;
}

// The IPv4 address in the last four bytes of an IPv6 one.
Address embedded(const Address &address) {
  return ipv4(address.bytes[12], address.bytes[13], address.bytes[14], address.bytes[15]);
}

// The IPv4 address `host` writes, if it is one.
bool parseIpv4(std::string_view host, Address &address) {
  address = {};
  for (unsigned index = 0; index < 4; ++index) {
    auto end = host.find('.');
    auto part = host.substr(0, end);
    if (part.empty() || (part.size() > 3) || ((end == std::string_view::npos) != (index == 3))) {
      return false;
    }
    unsigned value = 0;
    for (auto c : part) {
      if ((c < '0') || (c > '9')) {
        return false;
      }
      value = value * 10 + static_cast<unsigned>(c - '0');
    }
    if (value > 255) {
      return false;
    }
    address.bytes[index] = static_cast<uint8_t>(value);
    host.remove_prefix((index == 3) ? host.size() : end + 1);
  }
  return true;
}

// An IPv4 address written as an IPv6 one, as the IPv4 one it is.
Address unmapped(const Address &address) {
  Address mapped = ipv6(0);
  mapped.bytes[10] = mapped.bytes[11] = 0xff;
  return Prefix{mapped, 96}.contains(address) ? embedded(address) : address;
}

// Ranges that are local wherever the machine is.
const Prefix kLocalRanges[] = {
    {ipv4(10), 8},        // RFC 1918
    {ipv4(172, 16), 12},  // RFC 1918
    {ipv4(192, 168), 16}, // RFC 1918
    {ipv4(169, 254), 16}, // link-local
    {ipv4(100, 64), 10},  // shared address space (RFC 6598)
    {ipv4(224), 4},       // multicast
    {ipv4(0), 8},         // this network
    {ipv6(0xfe80), 10},   // link-local
    {ipv6(0xfec0), 10},   // site-local, which QEMU's user network still advertises
    {ipv6(0xfc00), 7},    // unique local
    {ipv6(0xff00), 8},    // multicast
};
} // namespace

Hosts::Hosts(const std::vector<std::string> &hosts) {
  for (const auto &host : hosts) {
    Address address;
    if (parseIpv4(host, address)) {
      numeric_.push_back(address);
    } else if (isHost(host)) {
      names_.push_back(host);
    }
  }
}

bool Hosts::mayLookUp(std::string_view name) const {
  return std::ranges::any_of(names_, [&](const auto &host) { return holdsName(host, name); });
}

void Hosts::found(const Address &address) {
  auto plain = unmapped(address);
  if (std::ranges::find(found_, plain) != found_.end()) {
    return;
  }
  if (found_.size() >= kMostAddresses) {
    found_.pop_front();
  }
  found_.push_back(plain);
}

bool Hosts::holds(const Address &address) const {
  auto plain = unmapped(address);
  return (std::ranges::find(numeric_, plain) != numeric_.end()) ||
         (std::ranges::find(found_, plain) != found_.end());
}

bool isLoopback(const Address &address) {
  if (!address.ipv6) {
    return address.bytes[0] == 127;
  }
  return std::all_of(address.bytes.begin(), address.bytes.begin() + 15,
                     [](uint8_t byte) { return byte == 0; }) &&
         (address.bytes[15] == 1);
}

Destination classify(const Address &address, const Surroundings &surroundings) {
  if (address.ipv6) {
    // An IPv4-mapped address, and one translated by NAT64 (RFC 6052), lead where their IPv4
    // address does; through a translator, this machine's are the translator's network. The route
    // is the IPv6 address's, so it says nothing of where the IPv4 one leads.
    Address mapped = ipv6(0);
    mapped.bytes[10] = mapped.bytes[11] = 0xff;
    auto translated = Prefix{ipv6(0x64, 0xff9b), 96}.contains(address);
    if (translated || Prefix{mapped, 96}.contains(address)) {
      auto through = classify(embedded(address), {surroundings.own, surroundings.onLink});
      if (!translated) {
        return through;
      }
      if (through != Destination::kInternet) {
        return Destination::kLocal;
      }
    }
  }

  auto unspecified =
      std::all_of(address.bytes.begin(), address.bytes.begin() + (address.ipv6 ? 16 : 4),
                  [](uint8_t byte) { return byte == 0; });
  if (unspecified || isLoopback(address) ||
      std::find(surroundings.own.begin(), surroundings.own.end(), address) !=
          surroundings.own.end()) {
    return Destination::kHost;
  }

  if (!address.ipv6 && std::all_of(address.bytes.begin(), address.bytes.begin() + 4,
                                   [](uint8_t byte) { return byte == 0xff; })) {
    return Destination::kLocal;
  }
  for (const auto &range : kLocalRanges) {
    if (range.contains(address)) {
      return Destination::kLocal;
    }
  }
  for (const auto &prefix : surroundings.onLink) {
    if (prefix.contains(address)) {
      return Destination::kLocal;
    }
  }
  return surroundings.tunneled ? Destination::kLocal : Destination::kInternet;
}

bool reaches(const Reach &reach, Destination destination, const Address &address) {
  switch (destination) {
  case Destination::kHost:
    return true;
  case Destination::kLocal:
    return reach.local;
  case Destination::kInternet:
    return reach.internet || (reach.hosts && reach.hosts->holds(address));
  }
  return false;
}

const char *scopeFor(Destination destination) {
  return (destination == Destination::kInternet) ? "network:internet" : "network:local";
}
} // namespace desktop::network
