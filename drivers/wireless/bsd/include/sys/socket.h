/*
 * Socket addresses, as OpenBSD lays them out: net80211 and the vendored interface headers use them
 * only for ioctl structures and link-level addresses.
 */
#ifndef _SYS_SOCKET_H_
#define _SYS_SOCKET_H_

#include <sys/types.h>

struct sockaddr {
  __uint8_t sa_len;
  sa_family_t sa_family;
  char sa_data[14];
};

struct sockaddr_storage {
  __uint8_t ss_len;
  sa_family_t ss_family;
  unsigned char __ss_pad1[6];
  __uint64_t __ss_pad2;
  unsigned char __ss_pad3[240];
};

#define AF_UNSPEC 0
#define AF_LOCAL 1
#define AF_UNIX AF_LOCAL
#define AF_INET 2
#define AF_LINK 18
#define AF_INET6 24
#define AF_MAX 36

#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3

#endif
