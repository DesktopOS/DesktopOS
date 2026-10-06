/*
 * bpf(4) is not built: every attach and tap is a no-op.
 */
#ifndef _NET_BPF_H_
#define _NET_BPF_H_
#include <sys/types.h>
#define BPF_DIRECTION_IN 1
#define BPF_DIRECTION_OUT 2
#define DLT_NULL 0
#define DLT_EN10MB 1
#define DLT_IEEE802_11 105
#define DLT_IEEE802_11_RADIO 127
#define bpfattach(...) ((void)0)
#define bpfdetach(...) ((void)0)
#define bpf_mtap(...) 0
#define bpf_mtap_hdr(...) 0
#define bpf_mtap_ether(...) 0
#endif
