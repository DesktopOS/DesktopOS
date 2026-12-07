/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   802.11ax (HE) as Intel's firmware is told of it
 *   Desktop Drivers
 **********************************************************/
#include "he.h"

#include <cstring>

namespace {
// Elements and element ID extensions.
constexpr uint8_t kExtension = 255;
constexpr uint8_t kHeCapabilities = 35;
constexpr uint8_t kMuEdcaParameters = 38;

// No constellation needs the packet extension.
constexpr uint8_t kNone = 7;

// The HE PHY capabilities' channel widths that add a pair of MCS maps to the element.
constexpr uint8_t kPhy0Width160 = 0x08;
constexpr uint8_t kPhy0Width8080 = 0x10;

constexpr uint8_t kPhy6ThresholdsPresent = 0x80;
constexpr int kPhy9PaddingShift = 6;
constexpr uint8_t kPadding8 = 1;
constexpr uint8_t kPadding16 = 2;

// Calls `visit` with the ID extension, body and body's length of each extended element.
template <typename Visit> void eachExtended(const uint8_t *elements, size_t length, Visit visit) {
  size_t at = 0;
  while (length - at >= 2) {
    size_t size = elements[at + 1];
    if (size > length - at - 2) {
      return;
    }
    if (elements[at] == kExtension && size >= 1) {
      visit(elements[at + 2], elements + at + 3, size - 1);
    }
    at += 2 + size;
  }
}

void setExtension(iwlmld_he_peer &peer, uint8_t eight, uint8_t sixteen) {
  for (auto &stream : peer.extension) {
    for (auto &width : stream) {
      width[0] = eight;
      width[1] = sixteen;
    }
  }
}

// Reads the packet extension an access point needs, as Linux's iwl_mld_fill_pkt_ext does: from its
// PPE thresholds if it has them, otherwise from its nominal packet padding.
void readExtension(iwlmld_he_peer &peer, const uint8_t *body, size_t length) {
  constexpr size_t kFixed = IWLMLD_HE_MAC_BYTES + IWLMLD_HE_PHY_BYTES;
  if (length < kFixed + 4) {
    return;
  }
  const uint8_t *phy = body + IWLMLD_HE_MAC_BYTES;
  if (!(phy[6] & kPhy6ThresholdsPresent)) {
    uint8_t padding = phy[9] >> kPhy9PaddingShift;
    if (padding == kPadding8) {
      setExtension(peer, 0, kNone);
    } else if (padding == kPadding16) {
      setExtension(peer, kNone, 0);
    }
    return;
  }

  // Bits from the least significant: three for the streams less one, four for the widths present,
  // then for each stream and width present the 16 us threshold and the 8 us one, three bits each.
  size_t start =
      kFixed + 4 + ((phy[0] & kPhy0Width160) ? 4 : 0) + ((phy[0] & kPhy0Width8080) ? 4 : 0);
  if (length <= start) {
    return;
  }
  const uint8_t *thresholds = body + start;
  size_t bits = (length - start) * 8;
  size_t bit = 7;
  auto next = [&] {
    uint8_t value = 0;
    for (int i = 0; i < 3; ++i, ++bit) {
      value |= static_cast<uint8_t>(((thresholds[bit / 8] >> (bit % 8)) & 1) << i);
    }
    return value;
  };
  int streams = (thresholds[0] & 7) + 1;
  int widths = (thresholds[0] >> 3) & 15;
  for (int stream = 0; stream < streams && stream < IWLMLD_HE_STREAMS; ++stream) {
    for (int width = 0; width < 4; ++width) {
      if (!(widths & (1 << width))) {
        continue;
      }
      if (bits - bit < 6) {
        return;
      }
      uint8_t sixteen = next();
      uint8_t eight = next();
      peer.extension[stream][width][0] = eight;
      peer.extension[stream][width][1] = sixteen;
    }
  }
}

// Reads an MU EDCA Parameter Set: a QoS Info byte, then for each category its ACI and AIFSN, its
// contention window exponents and its timer. Whether it differs from what `peer` had.
bool readMuEdca(iwlmld_he_peer &peer, const uint8_t *body, size_t length) {
  if (length < 1 + 3 * IWLMLD_HE_CATEGORIES) {
    return false;
  }
  iwlmld_he_peer read{};
  for (int i = 0; i < IWLMLD_HE_CATEGORIES; ++i) {
    const uint8_t *record = body + 1 + 3 * i;
    auto &category = read.mu_edca[(record[0] >> 5) & 3];
    category.aifsn = record[0] & 15;
    category.ecwmin = record[1] & 15;
    category.ecwmax = record[1] >> 4;
    category.time = record[2];
  }
  if (peer.has_mu_edca && !memcmp(peer.mu_edca, read.mu_edca, sizeof(read.mu_edca))) {
    return false;
  }
  peer.has_mu_edca = 1;
  memcpy(peer.mu_edca, read.mu_edca, sizeof(read.mu_edca));
  return true;
}
} // namespace

void iwlmld_he_fill_offer(iwlmld_he_offer *offer, int streams) {
  // Linux's iwl_iftype_cap for a station, with what iwl_nvm_fixup_sband_iftd adds at 5 GHz for this
  // card. The firmware does the work behind all of it: answering trigger frames, sounding, and
  // splitting A-MSDUs. PHY byte 0 is 40, 80 and 160 MHz; byte 6 lacks the bit for PPE thresholds,
  // and byte 9 has 16 us of nominal packet padding.
  static constexpr uint8_t kMac[IWLMLD_HE_MAC_BYTES] = {0x01, 0x78, 0x20, 0x8a, 0xc0, 0xab};
  static constexpr uint8_t kPhy[IWLMLD_HE_PHY_BYTES] = {0x0c, 0x3f, 0x4e, 0x09, 0xfd, 0x09,
                                                        0x0c, 0x16, 0x0f, 0xbc, 0x01};
  memcpy(offer->mac, kMac, sizeof(kMac));
  memcpy(offer->phy, kPhy, sizeof(kPhy));
  // Two bits for each of eight streams: 2 for MCS 0 to 11, 3 for none.
  offer->mcs = 0xfffa;
  if (streams < 2) {
    offer->phy[2] &= static_cast<uint8_t>(~0x04); // sending STBC
    offer->phy[5] = 0;                            // feedback dimensions beyond the first
    offer->phy[7] = 0x0e;                         // one column of feedback rather than two
    offer->mcs = 0xfffe;
  }
}

void iwlmld_he_read_association(iwlmld_he_peer *peer, const uint8_t *elements, size_t length) {
  *peer = {};
  setExtension(*peer, kNone, kNone);
  eachExtended(elements, length, [&](uint8_t id, const uint8_t *body, size_t size) {
    if (id == kHeCapabilities) {
      readExtension(*peer, body, size);
    } else if (id == kMuEdcaParameters) {
      readMuEdca(*peer, body, size);
    }
  });
}

int iwlmld_he_read_beacon(iwlmld_he_peer *peer, const uint8_t *elements, size_t length) {
  bool changed = false;
  eachExtended(elements, length, [&](uint8_t id, const uint8_t *body, size_t size) {
    if (id == kMuEdcaParameters) {
      changed = readMuEdca(*peer, body, size) || changed;
    }
  });
  return changed;
}

uint32_t iwlmld_he_htc_flags(const uint8_t mac[IWLMLD_HE_MAC_BYTES]) {
  // Linux's iwl_mld_get_htc_flags and enum iwl_he_htc_flags.
  uint32_t flags = 0;
  if (mac[0] & 0x01) {
    flags |= 1 << 0; // HT Control fields at all
  }
  // Link adaptation feedback, whose low bit is the second byte's top one.
  int adaptation = ((mac[2] & 0x01) << 1) | (mac[1] >> 7);
  if (adaptation >= 2) {
    flags |= static_cast<uint32_t>(adaptation) << 1; // 2 unsolicited, 3 both
  }
  if (mac[2] & 0x08) {
    flags |= 1 << 4; // buffer status reports
  }
  if (mac[3] & 0x02) {
    flags |= 1 << 5; // operating mode indication
  }
  if (mac[4] & 0x04) {
    flags |= 1 << 6; // bandwidth query reports
  }
  return flags;
}

uint32_t iwlmld_he_rates(uint16_t ours, uint16_t theirs, int streams) {
  int shift = 2 * (streams - 1);
  int own = (ours >> shift) & 3;
  int peer = (theirs >> shift) & 3;
  if (own == 3 || peer == 3) {
    return 0;
  }
  // 0 is MCS 0 to 7, 1 to 9 and 2 to 11.
  int highest = 7 + 2 * (own < peer ? own : peer);
  return (uint32_t{1} << (highest + 1)) - 1;
}
