/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <cstdint>
extern "C" {
#elif defined(_KERNEL)
#include <sys/types.h>
#else
#include <stddef.h>
#include <stdint.h>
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

// A PCI function the program has claimed for an OpenBSD driver: its configuration space and
// memory windows mapped, and its one message interrupt programmed into it. The driver reaches
// them through pcivar.h and bus.h. Register windows are indexed by base address register, as the
// Device Manager indexes them; the second half of a 64-bit register has no window of its own.
enum {
  BSD_PCI_NO_INTERRUPT = 0,
  BSD_PCI_MSI = 1,
  BSD_PCI_MSIX = 2,
};

//
// A function the devicetree describes comes with the properties of its node.
struct bsd_property {
  const char *name;
  const void *value;
  size_t length;
};

struct bsd_pci {
  const struct bsd_property *properties;
  size_t property_count;
  volatile void *configuration; // 4 KB of configuration space
  volatile void *windows[6];
  uint64_t window_sizes[6];
  int interrupt; // BSD_PCI_MSI or BSD_PCI_MSIX, whichever the program programmed

  // Set by the layer.
  int (*handler)(void *);
  void *handler_argument;
};

struct cfattach;
struct device;

// Attaches an OpenBSD driver, as autoconf(9) would, naming it `name` ("iwm0"), then runs any hook
// it deferred to config_mountroot. Returns the network interface it attached, or null if the
// driver did not match or gave up; either way `*device` is its softc, or null if it did not match.
// Can sleep, as attach hooks load firmware.
struct ifnet *bsd_pci_attach(struct bsd_pci *pci, const struct cfattach *driver, const char *name,
                             struct device **device);

// Runs the driver's interrupt handler, as the interrupt arriving would. Returns what it does: 0 if
// the device had nothing to say. Must not be called from a thread that sleeps in the layer, since
// the driver's sleeps wait on what the handler wakes.
int bsd_pci_interrupt(struct bsd_pci *pci);

// Internal: the pieces bsd_init starts.
int bsd_timeout_start(void);
int bsd_taskq_start(void);
void bsd_if_start_watchdogs(void);

#ifdef __cplusplus
}
#endif
