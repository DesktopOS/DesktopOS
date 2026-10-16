/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lwIP hooks
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <lwip/arch.h>

#ifdef __cplusplus
extern "C" {
#endif

struct netif;
struct pbuf;
struct ip6_addr;
struct ip4_addr;

// Called for every DHCP option lwIP does not interpret itself; records the DNS servers an
// acknowledgement names. Defined in interface.cpp.
void desktopDhcpOption(struct netif *netif, u8_t type, u8_t option, u8_t length, struct pbuf *pbuf,
                       u16_t offset);

// Chooses the interface for off-link IPv6 traffic, wired before wireless. Defined in interface.cpp.
struct netif *desktopIp6Route(const struct ip6_addr *source, const struct ip6_addr *destination);

// Chooses the interface for IPv4 traffic from `source`: the one holding that address, or for any
// address the wired one of those whose subnet holds `destination`. Null leaves the choice to lwIP,
// which falls back on the default interface. Defined in interface.cpp.
struct netif *desktopIp4Route(const struct ip4_addr *source, const struct ip4_addr *destination);

#ifdef __cplusplus
}
#endif
