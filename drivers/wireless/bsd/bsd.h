/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   OpenBSD compatibility layer: what the program calls
 *   Desktop Drivers
 **********************************************************/
#pragma once

// The layer's entry points for the program around it. These are plain C with opaque pointers, so
// C++ can call them without the compatibility headers, which would collide with the C library's.
// Every call except bsd_init needs the kernel lock (bsd_host_lock in host.h). See
// drivers/wireless.md.

#ifdef __cplusplus
#include <cstddef>
extern "C" {
#else
#include <stddef.h>
#endif

struct ifnet;
struct mbuf;

// Starts the layer: the mbuf allocator, the timeout thread and the system task queues. Takes the
// kernel lock itself. Returns 0 on success; a second call does nothing.
int bsd_init(void);

// Sends one Ethernet II frame, header included, as OpenBSD's Ethernet output would hand it to the
// interface. Returns an OpenBSD errno value.
int bsd_if_transmit(struct ifnet *ifp, const void *frame, size_t length);

// A received frame, as if_deliver hands it over: its length, a copy of its bytes, and freeing it.
size_t bsd_mbuf_length(struct mbuf *m);
void bsd_mbuf_copy(struct mbuf *m, void *output);
void bsd_mbuf_free(struct mbuf *m);

// Internal: the pieces bsd_init starts.
int bsd_timeout_start(void);
int bsd_taskq_start(void);
void bsd_if_start_watchdogs(void);

#ifdef __cplusplus
}
#endif
