/*
 * The parts of OpenBSD's <netinet/in.h> net80211 uses, to classify frames by IP header.
 */
#ifndef _NETINET_IN_H_
#define _NETINET_IN_H_
#include <sys/endian.h>
#include <sys/types.h>
#define IPPROTO_IP 0
#define IPPROTO_ICMP 1
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define IPPROTO_IPV6 41
#define IPPROTO_ICMPV6 58
struct in_addr {
  in_addr_t s_addr;
};
struct in6_addr {
  union {
    uint8_t __u6_addr8[16];
    uint16_t __u6_addr16[8];
    uint32_t __u6_addr32[4];
  } __u6_addr;
};
#define s6_addr __u6_addr.__u6_addr8
#define IPTOS_PREC_MASK 0xe0
#endif
