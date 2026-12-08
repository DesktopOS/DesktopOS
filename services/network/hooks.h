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

// Chooses the interface for IPv6 traffic with no scope: the one that has `destination` as its own
// address, the tunnel that has `source` or whose routes hold `destination`, or for other off-link
// traffic the wired one before the wireless. Null leaves the choice to lwIP. Defined in
// interface.cpp.
struct netif *desktopIp6Route(const struct ip6_addr *source, const struct ip6_addr *destination);

// Chooses the interface for IPv4 traffic from `source`: the one that has `destination` as its own
// address, then the one that has `source`, or for any source the wired one of those whose subnet
// holds `destination`, then the tunnel whose routes do. Null leaves the choice to lwIP, which falls
// back on the default interface. Defined in interface.cpp.
struct netif *desktopIp4Route(const struct ip4_addr *source, const struct ip4_addr *destination);

// Called for every IPv4 and IPv6 packet that arrives, before lwIP has checked more than its
// version. Frees one for a tunnel's address that came by another interface, and returns nonzero.
// Defined in tunnel.cpp.
int desktopIp4Input(struct pbuf *packet, struct netif *input);
int desktopIp6Input(struct pbuf *packet, struct netif *input);

// Called for every segment lwIP has matched to a connection or listener, its header's numbers in
// host order and `packet` holding only its data; counts the order data arrives in. Always lets the
// segment through. Defined in socket.cpp.
err_t desktopTcpInput(const struct tcp_pcb *pcb, const struct tcp_hdr *header,
                      const struct pbuf *packet);

#ifdef __cplusplus
}
#endif
