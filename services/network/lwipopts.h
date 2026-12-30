/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lwIP configuration
 *   Desktop Network Service
 **********************************************************/
#pragma once

// lwIP as the network service runs it: the raw callback API on the service's one executor thread,
// with no operating system layer and no locking. Every option not set here keeps lwIP's default in
// external/lwip/src/include/lwip/opt.h. See services/network.md.

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0

// The service keeps lwIP's timeouts itself, so a cyclic timer runs only while it has something to
// count down (timeouts.h).
#define LWIP_TIMERS_CUSTOM 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0

// Memory and pools come from malloc rather than static arrays sized at build time, so nothing here
// has to guess how many connections a desktop opens.
#define MEM_LIBC_MALLOC 1
#define MEMP_MEM_MALLOC 1
#define MEM_ALIGNMENT 8

#define LWIP_IPV4 1
#define LWIP_IPV6 1
#define LWIP_IPV6_AUTOCONFIG 1
#define LWIP_IPV6_MLD 1

// Multicast DNS is IPv4 multicast too, which routers and switches pass on only to machines that say
// they are in the group.
#define LWIP_IGMP 1

// Reassembly otherwise keeps a pointer inside the 8-byte fragment header, which a 64-bit pointer
// does not fit.
#define IPV6_FRAG_COPYHEADER 1
#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_ICMP 1
#define LWIP_RAW 1
#define LWIP_UDP 1
#define LWIP_TCP 1
#define LWIP_DHCP 1

// Address conflict detection probes for seconds before a lease is used. Left for when there is a
// network on which conflicts are worth the delay.
#define LWIP_DHCP_DOES_ACD_CHECK 0

// DHCP tells the server the system's host name (option 12), which a home router lists the machine
// by and may register in its own DNS. A request's options take 28 bytes besides the name, which is
// up to 63, more than the 68 lwIP allows by default for the options of a message it sends. Received
// messages are read from their pbufs and are not limited by this.
#define LWIP_NETIF_HOSTNAME 1
#define DHCP_OPTIONS_LEN 128

// The service's own resolver list, per interface, is filled from the DHCP option hook below, so
// lwIP's resolver and its single global list are not built.
#define LWIP_DNS 0
#define LWIP_HOOK_FILENAME "hooks.h"
#define LWIP_HOOK_DHCP_PARSE_OPTION(netif, dhcp, state, msg, type, option, length, pbuf, offset)   \
  desktopDhcpOption(netif, type, option, length, pbuf, offset)

// lwIP routes off-link IPv6 traffic to the first router it knows; the service looks for a tunnel
// first, and prefers a wired interface's routers to a wireless one's, as it does for IPv4's default
// interface.
#define LWIP_HOOK_IP6_ROUTE(source, destination) desktopIp6Route(source, destination)

// lwIP sends IPv4 to the first interface whose subnet holds the destination; the service prefers a
// wired one when two share it, keeps traffic from an address on that address's interface, and has
// routes into tunnels, which lwIP has no notion of.
#define LWIP_HOOK_IP4_ROUTE_SRC(source, destination) desktopIp4Route(source, destination)

// A tunnel's address is reached only through the tunnel, and from this machine; lwIP takes a packet
// for any of the machine's addresses from any interface.
#define LWIP_HOOK_IP4_INPUT(packet, input) desktopIp4Input(packet, input)
#define LWIP_HOOK_IP6_INPUT(packet, input) desktopIp6Input(packet, input)

// Counts segments that arrive out of order, for Network.counters.
#define LWIP_HOOK_TCP_INPACKET_PCB(pcb, header, optionLength, firstLength, second, packet)         \
  desktopTcpInput(pcb, header, packet)

// Without LWIP_DNS, lwIP leaves DNS servers out of the options its client asks for. QEMU's DHCP
// server sends them unasked; most others, home routers included, send only what is requested.
#define DHCP_ADD_EXTRA_REQUEST_OPTIONS , DHCP_OPTION_DNS_SERVER

#define LWIP_NETIF_LOOPBACK 1
#define LWIP_HAVE_LOOPIF 1
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK 1
#define LWIP_NETIF_EXT_STATUS_CALLBACK 1

// Received frames are pbufs over the driver's buffers, freed back to it; see interface.cpp.
#define LWIP_SUPPORT_CUSTOM_PBUF 1

// SO_REUSEADDR, and a listening socket's backlog counting connections not yet accepted rather than
// only those still in their handshake. See socket.cpp.
#define SO_REUSE 1
#define TCP_LISTEN_BACKLOG 1

// Throughput is at most the window over the round trip, so the windows are scaled: 768 KB each
// way keeps a link of 1.5 Gb/s busy at a round trip of 4 ms, about what Wi-Fi takes. The receive
// window must fit the client's receive ring (kStreamRingSize in user-include/network/socket.h),
// since the window reopens only as the client consumes.
#define TCP_MSS 1460
#define LWIP_WND_SCALE 1
#define TCP_RCV_SCALE 4
#define TCP_WND (768 * 1024)
#define TCP_SND_BUF (768 * 1024)
#define TCP_SND_QUEUELEN (4 * TCP_SND_BUF / TCP_MSS)
#define MEMP_NUM_TCP_SEG TCP_SND_QUEUELEN

// lwIP measures send space in 16 bits, so the point below which a socket counts as writable again
// is set rather than left at half the buffer.
#define TCP_SNDLOWAT (32 * 1024)

// Selective acknowledgements tell a sender which segments after a loss arrived, so it resends only
// the missing ones rather than one per round trip or everything after the gap. A whole window may
// be held out of order; Interface::receive copies frames once lwIP holds half a driver's buffers.
#define LWIP_TCP_SACK_OUT 1
#define TCP_OOSEQ_MAX_BYTES TCP_WND

// Protocol counters for Network.counters, 32 bits wide rather than 16. They still wrap. The MIB2
// ones include TCP's fast retransmissions, which no other counter does.
#define LWIP_STATS 1
#define LWIP_STATS_LARGE 1
#define MIB2_STATS 1
#define LWIP_STATS_DISPLAY 0
