/*
 * malloc(9) over the host's heap. The type argument is accepted and ignored.
 */
#ifndef _SYS_MALLOC_H_
#define _SYS_MALLOC_H_

#include <sys/types.h>

#define M_WAITOK 0x0001
#define M_NOWAIT 0x0002
#define M_CANFAIL 0x0004
#define M_ZERO 0x0008

#define M_FREE 0
#define M_DEVBUF 2
#define M_PCB 4
#define M_RTABLE 5
#define M_IFADDR 9
#define M_SYSCTL 11
#define M_COUNTERS 12
#define M_IOCTLOPS 14
#define M_TEMP 127
#define M_80211_CRYPTO 143
#define M_80211_NODE 144
#define M_80211_RSN 145
#define M_80211_NODE_RX 146
#define M_FW 147

void *bsd_malloc(size_t, int, int);
void *bsd_mallocarray(size_t, size_t, int, int);
void bsd_free(void *, int, size_t);
#define malloc(size, type, flags) bsd_malloc((size), (type), (flags))
#define mallocarray(count, size, type, flags) bsd_mallocarray((count), (size), (type), (flags))
#define free(addr, type, size) bsd_free((addr), (type), (size))

#endif
