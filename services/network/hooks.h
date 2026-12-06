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
#include <lwip/err.h>

#ifdef __cplusplus
extern "C" {
#endif

struct netif;
struct pbuf;
struct tcp_hdr;
struct tcp_pcb;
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

// Called for every segment lwIP has matched to a connection or listener, its header's numbers in
// host order and `packet` holding only its data; counts the order data arrives in. Always lets the
// segment through. Defined in socket.cpp.
err_t desktopTcpInput(const struct tcp_pcb *pcb, const struct tcp_hdr *header,
                      const struct pbuf *packet);

#ifdef __cplusplus
}
#endif
