/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network addresses
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <stdint.h>

// IP addresses and prefixes as the network service and its clients hold them, whatever the socket
// library or the TCP/IP stack calls them. Header only and free of both, so host tests can use it.
namespace desktop::network {

// An IPv4 or IPv6 address, most significant byte first; IPv4 uses the first four bytes.
struct Address {
  bool ipv6 = false;
  std::array<uint8_t, 16> bytes{};

  // How many bits an address of its family has.
  constexpr unsigned bits() const { return ipv6 ? 128 : 32; }

  bool operator==(const Address &) const = default;
};

// An address and how many of its leading bits a prefix keeps.
struct Prefix {
  Address address;
  unsigned length = 0;

  bool operator==(const Prefix &) const = default;

  // Whether `other` is of the same family and its first `length` bits are this prefix's. Nothing is
  // in a prefix longer than its family's addresses.
  constexpr bool contains(const Address &other) const {
    if ((other.ipv6 != address.ipv6) || (length > address.bits())) {
      return false;
    }
    auto whole = length / 8;
    if (!std::equal(other.bytes.begin(), other.bytes.begin() + whole, address.bytes.begin())) {
      return false;
    }
    auto bits = length % 8;
    if (!bits) {
      return true;
    }
    auto mask = static_cast<uint8_t>(0xff << (8 - bits));
    return (other.bytes[whole] & mask) == (address.bytes[whole] & mask);
  }

  // The same prefix with every bit past its length zero, as a route is written.
  constexpr Prefix network() const {
    auto masked = *this;
    for (unsigned bit = length; bit < address.bits(); ++bit) {
      masked.address.bytes[bit / 8] &= static_cast<uint8_t>(~(0x80 >> (bit % 8)));
    }
    return masked;
  }
};
} // namespace desktop::network
