/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Addresses as lwIP has them
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <cstring>
#include <lwip/ip_addr.h>
#include <network/address.h>

// Between lwIP's addresses and the ones reach and routes are decided by.
namespace desktop::network {

inline Address addressOf(const ip4_addr_t &address) {
  Address converted;
  memcpy(converted.bytes.data(), &address.addr, 4);
  return converted;
}

// Without the zone, which only lwIP's routing reads.
inline Address addressOf(const ip6_addr_t &address) {
  Address converted;
  converted.ipv6 = true;
  memcpy(converted.bytes.data(), address.addr, 16);
  return converted;
}

inline Address addressOf(const ip_addr_t &address) {
  return IP_IS_V6_VAL(address) ? addressOf(*ip_2_ip6(&address)) : addressOf(*ip_2_ip4(&address));
}

inline ip_addr_t lwipAddress(const Address &address) {
  ip_addr_t converted{};
  if (address.ipv6) {
    IP_SET_TYPE_VAL(converted, IPADDR_TYPE_V6);
    memcpy(ip_2_ip6(&converted)->addr, address.bytes.data(), 16);
  } else {
    IP_SET_TYPE_VAL(converted, IPADDR_TYPE_V4);
    memcpy(&ip_2_ip4(&converted)->addr, address.bytes.data(), 4);
  }
  return converted;
}
} // namespace desktop::network
