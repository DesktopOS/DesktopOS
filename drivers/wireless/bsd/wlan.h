/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   OpenBSD compatibility layer: a radio's control half
 *   Desktop Drivers
 **********************************************************/
#pragma once

// What drivers/wireless/radio.cpp needs from net80211 to serve the Wireless interface
// (drivers/wireless.capnp) for one radio: scanning, joining, leaving and its status, done the way
// ifconfig does them, through net80211's ioctls. Plain C with fixed-size fields, so neither side
// needs the other's headers. Every call needs the kernel lock; the ones that can sleep say so and
// must not be made from a thread whose blocking would stall the radio, such as a driver's executor.
// See drivers/wireless.md.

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

// Ordinals of Wireless.Security, Wireless.State and Wireless.Failure.
enum {
  BSD_WLAN_OPEN = 0,
  BSD_WLAN_WEP = 1,
  BSD_WLAN_WPA2_PERSONAL = 2,
  BSD_WLAN_WPA3_PERSONAL = 3,
  BSD_WLAN_ENTERPRISE = 4,
};

// Ordinals of Wireless.Standard.
enum {
  BSD_WLAN_LEGACY = 0,
  BSD_WLAN_HT = 1,
  BSD_WLAN_VHT = 2,
  BSD_WLAN_HE = 3,
};

enum {
  BSD_WLAN_IDLE = 0,
  BSD_WLAN_JOINING = 1,
  BSD_WLAN_JOINED = 2,
};

enum {
  BSD_WLAN_FAILURE_NONE = 0,
  BSD_WLAN_FAILURE_NOT_FOUND = 1,
  BSD_WLAN_FAILURE_REJECTED = 2,
  BSD_WLAN_FAILURE_NO_ANSWER = 3,
  BSD_WLAN_FAILURE_WRONG_KEY = 4,
  BSD_WLAN_FAILURE_DEAUTHENTICATED = 5,
  BSD_WLAN_FAILURE_LOST = 6,
};

struct bsd_wlan_channel {
  uint16_t number;
  uint32_t frequency;
  uint8_t band; // 0 for 2.4 GHz, 1 for 5 GHz, Wireless.Band's ordinals
  uint8_t passive;
};

struct bsd_wlan_network {
  uint8_t ssid[32];
  uint8_t ssid_length;
  uint8_t bssid[6];
  struct bsd_wlan_channel channel;
  int16_t signal; // dBm
  uint8_t security;
  uint64_t bits_per_second;
};

struct bsd_wlan_status {
  uint8_t state;
  uint8_t ssid[32];
  uint8_t ssid_length;
  uint8_t bssid[6];
  uint8_t has_bss; // whether bssid, channel, signal and rate describe an access point
  struct bsd_wlan_channel channel;
  int16_t signal;
  uint64_t bits_per_second;

  // How the radio transmits to the access point, as rate selection last chose: 802.11a/b/g
  // (`mcs` and `streams` zero), 802.11n, 802.11ac or 802.11ax, the channel width in MHz, and
  // whether the standard's shortest guard interval is used. `bits_per_second` is that rate. All
  // but it, the standard and the width are zero with a driver that calls bsd_wlan_set_rate.
  uint8_t standard;
  uint8_t mcs;
  uint8_t streams;
  uint16_t width;
  uint8_t short_guard;

  // How many traffic classes have a block acknowledgment agreement with the access point in
  // each direction: those whose frames travel aggregated.
  uint8_t transmit_aggregation;
  uint8_t receive_aggregation;

  uint8_t failure;
  uint16_t reason;
  uint8_t radio_off;
  uint8_t link_up; // the ethernet side's link: frames flow
};

// Where the layer reports to the program, on a layer thread holding the kernel lock. `deliver` is
// handed each received Ethernet frame, which it then owns; `changed` is told that the status may
// have changed, and reads it later; `room`, which may be null, is told that bsd_wlan_has_room may
// answer differently, after it answered no.
struct bsd_wlan_hooks {
  void (*deliver)(void *argument, struct mbuf *m);
  void (*changed)(void *argument);
  void (*room)(void *argument);
  void *argument;
};

// Takes over a radio a driver has attached: its received frames, its link and state changes. Call
// after ieee80211_media_init, once the driver has installed its own state handler.
int bsd_wlan_attach(struct ifnet *ifp, const struct bsd_wlan_hooks *hooks);

// Gives the layer a driver's way to end the scan it is running at once, so that net80211 chooses
// from what it has heard as that scan ends, as it does when a scan finishes. A join of a radio a
// scan left up calls it on the control thread, where it may sleep; without it the join waits for
// the scan under way to finish.
void bsd_wlan_set_end_scan(struct ifnet *ifp, int (*end_scan)(struct ifnet *));

// The radio's address and the channels it may use.
void bsd_wlan_address(struct ifnet *ifp, uint8_t address[6]);
size_t bsd_wlan_channels(struct ifnet *ifp, struct bsd_wlan_channel *channels, size_t capacity);

// Lists what the radio has heard. When it is not joined to anything this first runs one full scan,
// bringing the radio up if it was down, so it can sleep for as long as a scan takes. A radio it
// brought up keeps scanning for a while afterwards, so a join soon after starts from it, and then
// goes down unless a join was asked for. With `frequencies` (MHz), and no name, that scan covers
// only those of the radio's channels, where the driver can limit a scan
// (bsd_wlan_set_limited_scans) and one of them is the radio's; otherwise it covers every channel.
// What the radio heard on other channels before is listed too. With a name, that scan probes for
// it, which finds an access point that leaves its name out of its beacons, without joining what
// answers; a radio asked to join a network cannot probe, and answers EBUSY. A radio its switch
// holds off answers EPERM. Returns an OpenBSD errno value; `count` is how many networks were
// written.
int bsd_wlan_scan(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length,
                  const uint16_t *frequencies, size_t frequency_count,
                  struct bsd_wlan_network *networks, size_t capacity, size_t *count);

// Bytes in the bitmap of IEEE channel numbers bsd_wlan_take_scan_limit fills, one bit each.
#define BSD_WLAN_CHANNEL_BYTES 32

// Says the driver limits a scan to the channels bsd_wlan_take_scan_limit gives.
void bsd_wlan_set_limited_scans(struct ifnet *ifp);

// For a driver starting a scan of every channel (a pass of net80211's): whether the layer limits
// this one to some channels, and if so which, as a bitmap of IEEE channel numbers of
// BSD_WLAN_CHANNEL_BYTES bytes. Taking a limit ends it, so the scan after covers every channel.
int bsd_wlan_take_scan_limit(struct ifnet *ifp, uint8_t *channels);

// Joins a network, replacing any earlier request: `bssid` may be null, and `pmk` is 32 bytes for
// BSD_WLAN_WPA2_PERSONAL and ignored for BSD_WLAN_OPEN. Returns once joining has begun, or an
// OpenBSD errno value; EOPNOTSUPP for security this layer cannot join. A radio its switch holds off
// begins once the switch is released. Can sleep.
//
// A join that keeps failing its handshake is given up on the control thread (bsd_wlan_defer), which
// leaves the network and so clears the name and key; the status reports the wrong key before that
// finishes. Join on the control thread, so a join follows a give-up already under way rather than
// being undone by it.
int bsd_wlan_join(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length, const uint8_t *bssid,
                  int security, const uint8_t *pmk);

// Sets the network name and WPA2-PSK key (or none, when `pmk` is null) a radio uses, as
// bsd_wlan_join does, without bringing it up or tracking a join: what a driver's own access point
// is configured with. Can sleep.
int bsd_wlan_configure(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length,
                       const uint8_t *pmk);

// Leaves whatever the radio is joined to, deauthenticating from its access point, and takes it
// down. Can sleep.
int bsd_wlan_leave(struct ifnet *ifp);

void bsd_wlan_read_status(struct ifnet *ifp, struct bsd_wlan_status *status);

// For a driver whose firmware knows the signal and the rate and is asked for them: says so, which
// bsd_wlan_measures answers. bsd_wlan_measure then has the driver ask, and can sleep; the status
// read afterwards has the answers.
void bsd_wlan_set_measures(struct ifnet *ifp);
int bsd_wlan_measures(struct ifnet *ifp);
void bsd_wlan_measure(struct ifnet *ifp);

// What became of the frames the radio received since it attached. `frames` are the Ethernet frames
// net80211 handed on. The next four count data frames net80211 or the driver refused for their
// protection: ones that failed to decrypt or verify, replays of ones already received, ones that
// came unprotected on a protected network, and ones that came before the key handshake finished.
// `key_messages` counts key handshake messages from the access point, including each group key
// renewal, and `key_refused` those refused as replays or for a bad MIC. `errors` is the driver's
// count of receive errors, which includes some of the refusals again. The 32-bit counts wrap.
struct bsd_wlan_received {
  uint64_t frames;
  uint32_t undecryptable;
  uint32_t replayed;
  uint32_t unprotected;
  uint32_t unauthorized;
  uint32_t key_messages;
  uint32_t key_refused;
  uint64_t errors;

  // Frames received again after they had arrived, and frames that came after their place in a
  // block acknowledgment session had been given up on. Both are dropped.
  uint32_t duplicates;
  uint32_t late;
};

void bsd_wlan_read_received(struct ifnet *ifp, struct bsd_wlan_received *received);

// What became of the frames given to the radio to send since it attached. `frames` were queued for
// the driver, `dropped` found the queue full, and `errors` are the driver's: frames it could not
// send, or sent outside an aggregate without an acknowledgment. `aggregated` counts the frames sent
// in aggregates, each as often as it was sent, and `acknowledged` those the access point confirmed,
// so the difference is what had to be sent again or was lost. Both stay zero with a driver that
// does not call bsd_wlan_count_aggregate.
struct bsd_wlan_sent {
  uint64_t frames;
  uint64_t dropped;
  uint64_t errors;
  uint64_t aggregated;
  uint64_t acknowledged;

  // The aggregates those frames went in.
  uint64_t aggregates;

  // Frames the driver was done with, acknowledged or not, how long they spent with it in all, and
  // the longest any did. Zero with a driver that does not call bsd_wlan_count_finished.
  uint64_t finished;
  uint64_t nanoseconds;
  uint64_t longest_nanoseconds;
};

void bsd_wlan_read_sent(struct ifnet *ifp, struct bsd_wlan_sent *sent);

// For a driver told how each aggregate went: the frames in one it sent, and how many of them the
// access point acknowledged.
void bsd_wlan_count_aggregate(struct ifnet *ifp, unsigned int sent, unsigned int acknowledged);

// For a driver that negotiates 802.11ax, whose rates net80211 has no tables of: the rate its
// selection last chose, with the channel width in MHz and the guard interval in tenths of a
// microsecond (8, 16 or 32). Reported while the access point is an 802.11ax one.
void bsd_wlan_set_he_rate(struct ifnet *ifp, int mcs, int streams, int width, int guard);

// For a driver whose firmware chooses the rate and says only how fast it is: that, and the channel
// width in MHz. Reported in place of what net80211 would say, with the newest standard that has
// such a rate at that width.
void bsd_wlan_set_rate(struct ifnet *ifp, uint64_t bits_per_second, int width);

// Such a rate in bits per second, or zero if 802.11ax has no such rate.
uint64_t bsd_wlan_he_rate(int mcs, int streams, int width, int guard);

// For a driver to say how long it has held a frame it is done with.
void bsd_wlan_count_finished(struct ifnet *ifp, uint64_t nanoseconds);

// Whether the radio's send queue has room for another frame from the program. The program keeps
// frames it has no room for, rather than have bsd_if_transmit drop them, and asks again once the
// `room` or `changed` hook is called. The queue takes more than this allows, so the key handshake
// frames net80211 sends through it are not dropped behind the program's. A radio that is not joined
// takes frames, and drops them once the queue is full, as nothing says when it will send again.
int bsd_wlan_has_room(struct ifnet *ifp);

// Whether two statuses differ in more than what the radio measures: signal, rate and aggregation,
// which change all the time without anything happening to the association.
int bsd_wlan_status_changed(const struct bsd_wlan_status *before,
                            const struct bsd_wlan_status *after);

// For a driver whose radio a hardware switch can turn off: whether the switch holds it off now.
// Call whenever the switch may have changed, such as after each interrupt; a change is reported as
// a status change. While it holds the radio off, the status's `radio_off` is set and scans answer
// EPERM. A driver's own handling turns the radio off, and back on if it was up, as iwm's does.
void bsd_wlan_set_killed(struct ifnet *ifp, int killed);

// For a driver whose signal levels count up from a floor rather than being dBm, as iwm's do when
// it sets ic_max_rssi: the level in dBm its zero stands for. Signals are reported as zero until a
// driver that normalizes them says this.
void bsd_wlan_set_signal_floor(struct ifnet *ifp, int16_t floor);

// A driver passes each received 802.11 frame through this before ieee80211_input, so the reason
// an access point gives for ending an association is seen; net80211 does not keep it.
void bsd_wlan_observe(struct ifnet *ifp, struct mbuf *m);

// Runs `function(argument)` on the layer's control thread, holding the kernel lock, where it may
// sleep. Returns 0, or ENOMEM.
int bsd_wlan_defer(void (*function)(void *), void *argument);

#ifdef __cplusplus
}
#endif
