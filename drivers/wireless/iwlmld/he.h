/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   802.11ax (HE) as Intel's firmware is told of it
 *   Desktop Drivers
 **********************************************************/
#pragma once

// In C, the OpenBSD layer's headers, which if_iwx.c includes first, define the integer types.
#ifdef __cplusplus
#include <cstddef>
#include <cstdint>

extern "C" {
#endif

#define IWLMLD_HE_MAC_BYTES 6
#define IWLMLD_HE_PHY_BYTES 11

// The spatial streams and channel widths (20, 40, 80, 160 and 320 MHz) the firmware keeps packet
// extension thresholds for, and the access categories.
#define IWLMLD_HE_STREAMS 2
#define IWLMLD_HE_WIDTHS 5
#define IWLMLD_HE_CATEGORIES 4

// What the card offers an access point on a 5 GHz channel, in the HE Capabilities element's layout.
// `mcs` is the map for receiving and for transmitting, at 80 MHz and narrower and at 160 MHz.
struct iwlmld_he_offer {
  uint8_t mac[IWLMLD_HE_MAC_BYTES];
  uint8_t phy[IWLMLD_HE_PHY_BYTES];
  uint16_t mcs;
};

// Fills the offer for a card with `streams` (1 or 2) spatial streams in both directions: what
// Linux's iwl_nvm_fixup_sband_iftd makes it, but for the packet padding. Linux sends thresholds
// that ask for 16 us on 80 MHz and wider; net80211 sends none, so this asks for 16 us throughout.
void iwlmld_he_fill_offer(struct iwlmld_he_offer *offer, int streams);

// What the firmware is told of an access point that net80211 does not keep.
struct iwlmld_he_peer {
  // From its HE Capabilities: by stream and width, the lowest constellation that needs 8 us of
  // packet extension and the lowest that needs 16 us, 7 being none.
  uint8_t extension[IWLMLD_HE_STREAMS][IWLMLD_HE_WIDTHS][2];

  // Its MU EDCA Parameter Set, by ACI (best effort, background, video, voice): how the station
  // contends for a while after the access point has scheduled its transmissions. `time` is in
  // units of 8 TU.
  uint8_t has_mu_edca;
  struct {
    uint8_t aifsn;
    uint8_t ecwmin;
    uint8_t ecwmax;
    uint8_t time;
  } mu_edca[IWLMLD_HE_CATEGORIES];
};

// Reads an association response's elements into `peer`, replacing all of it.
void iwlmld_he_read_association(struct iwlmld_he_peer *peer, const uint8_t *elements,
                                size_t length);

// Reads a beacon's elements, of which only the MU EDCA parameters may change while associated.
// Whether they did.
int iwlmld_he_read_beacon(struct iwlmld_he_peer *peer, const uint8_t *elements, size_t length);

// Which kinds of HT Control field an access point takes, from its HE MAC capabilities, as
// STA_CONFIG_CMD's htc_flags.
uint32_t iwlmld_he_htc_flags(const uint8_t mac[IWLMLD_HE_MAC_BYTES]);

// The MCS indices, as a bitmap, that may be sent with `streams` spatial streams by a station whose
// transmit map is `ours` to one whose receive map is `theirs`.
uint32_t iwlmld_he_rates(uint16_t ours, uint16_t theirs, int streams);

#ifdef __cplusplus
}
#endif
