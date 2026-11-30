/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The simulated radio's medium
 *   Desktop Drivers
 **********************************************************/
#pragma once

// Radios that share a software medium, each net80211 over a driver that delivers what it sends to
// every other radio tuned to the same channel and in range. One is the station the system joins
// networks with; the rest are access points, net80211 in host AP mode. Every call needs the kernel
// lock (bsd_host_lock), and those that configure a radio can sleep, so the program makes them on
// the layer's control thread. See drivers/wireless.md, Testing under QEMU.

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

// The station, created once, at address 02:00:00:00:01:00. Null if it could not be attached.
struct ifnet *sim_station(void);

// Starts an access point serving `ssid` on `channel` (2.4 GHz channels 1, 6 and 11, 5 GHz 36, 40,
// 44 and 48), with WPA2-PSK and the 32-byte `pmk`, or open when it is null. A `hidden` one leaves
// its name out of its beacons and answers only probes that name it. Each has its own address,
// 02:00:00:00:02:nn. `deliver` is handed every Ethernet frame the access point receives from a
// station for somewhere other than its own network, and then owns it: the bridge. Null when there
// is no room or the channel is not one of those. Can sleep.
struct ifnet *sim_access_point_start(const uint8_t *ssid, size_t ssid_length, uint16_t channel,
                                     const uint8_t *pmk, int hidden,
                                     void (*deliver)(void *, struct mbuf *), void *argument);

// Stops an access point and frees it. Its stations stop hearing it, as when one is switched off.
// Can sleep.
void sim_access_point_stop(struct ifnet *ifp);

// The signal in dBm at which two radios hear each other, both ways. Zero puts them out of range.
// Radios start at -50.
void sim_set_signal(struct ifnet *one, struct ifnet *other, int16_t signal);

// Sets the station's radio kill switch, as a laptop's hardware switch does, and reports it to the
// layer: on stops the radio and keeps it from starting, and off starts it again if it was up.
void sim_set_killed(struct ifnet *ifp, int killed);

// Gives every station of an access point a new group key.
void sim_rekey(struct ifnet *ifp);

void sim_address(struct ifnet *ifp, uint8_t address[6]);

// Ends the station's scan where it has got to, for bsd_wlan_set_end_scan, as a firmware scan ends
// when aborted: net80211 chooses from what it has heard.
int sim_end_scan(struct ifnet *ifp);

#ifdef __cplusplus
}
#endif
