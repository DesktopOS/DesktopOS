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

namespace desktop::network {
namespace {
// Whether the first `length` bits of `address` are `prefix`'s.
bool within(const Address &address, const Address &prefix, unsigned length) {
  if (address.ipv6 != prefix.ipv6 || length > (address.ipv6 ? 128u : 32u)) {
    return false;
  }
  auto whole = length / 8;
  if (!std::equal(address.bytes.begin(), address.bytes.begin() + whole, prefix.bytes.begin())) {
    return false;
  }
  auto bits = length % 8;
  if (!bits) {
    return true;
  }
  auto mask = static_cast<uint8_t>(0xff << (8 - bits));
  return (address.bytes[whole] & mask) == (prefix.bytes[whole] & mask);
}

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
    // address does; through a translator, this machine's are the translator's network.
    Address mapped = ipv6(0);
    mapped.bytes[10] = mapped.bytes[11] = 0xff;
    if (within(address, mapped, 96)) {
      return classify(embedded(address), surroundings);
    }
    if (within(address, ipv6(0x64, 0xff9b), 96)) {
      auto through = classify(embedded(address), surroundings);
      return (through == Destination::kHost) ? Destination::kLocal : through;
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
    if (within(address, range.address, range.length)) {
      return Destination::kLocal;
    }
  }
  for (const auto &prefix : surroundings.onLink) {
    if (within(address, prefix.address, prefix.length)) {
      return Destination::kLocal;
    }
  }
  return Destination::kInternet;
}

bool reaches(const Reach &reach, Destination destination) {
  switch (destination) {
  case Destination::kHost:
    return true;
  case Destination::kLocal:
    return reach.local;
  case Destination::kInternet:
    return reach.internet;
  }
  return false;
}

const char *scopeFor(Destination destination) {
  return (destination == Destination::kInternet) ? "network:internet" : "network:local";
}
} // namespace desktop::network
