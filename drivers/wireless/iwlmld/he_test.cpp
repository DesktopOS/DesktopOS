/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   802.11ax (HE) settings tests
 **********************************************************/
#include "he.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
// An access point's HE Capabilities, HE Operation and MU EDCA Parameter Set on an 80 MHz channel at
// 5 GHz, from Linux's capture of the XPS 13's card joining it on 2026-11-30. What Linux told the
// firmware of it then is what the tests expect.
const std::vector<uint8_t> kCapabilities = {
    0xff, 0x27, 0x23,                                                 // the element
    0x01, 0x00, 0x08, 0x12, 0x00, 0x10,                               // MAC
    0x4c, 0x20, 0x02, 0xc0, 0x00, 0x5b, 0x81, 0x00, 0x00, 0xcc, 0x00, // PHY
    0xaa, 0xff, 0xaa, 0xff, 0xaa, 0xff, 0xaa, 0xff,                   // MCS maps, 80 and 160 MHz
    0x7b, 0x1c, 0xc7, 0x71, 0x1c, 0xc7, 0x71, 0x1c, 0xc7, 0x71, 0x1c, 0xc7, 0x71, // PPE thresholds
};
const std::vector<uint8_t> kOperation = {0xff, 0x07, 0x24, 0x04, 0x00, 0x01, 0x04, 0xfc, 0xff};
const std::vector<uint8_t> kMuEdca = {0xff, 0x0e, 0x26, 0x00, 0x00, 0xa4, 0x08, 0x20,
                                      0xa4, 0x08, 0x40, 0x43, 0x08, 0x60, 0x32, 0x08};

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

std::vector<uint8_t> join(std::initializer_list<std::vector<uint8_t>> elements) {
  std::vector<uint8_t> all;
  for (const auto &element : elements) {
    all.insert(all.end(), element.begin(), element.end());
  }
  return all;
}

iwlmld_he_peer associate(const std::vector<uint8_t> &elements) {
  iwlmld_he_peer peer;
  memset(&peer, 0xa5, sizeof(peer));
  iwlmld_he_read_association(&peer, elements.data(), elements.size());
  return peer;
}

bool extends(const iwlmld_he_peer &peer, int stream, int width, uint8_t eight, uint8_t sixteen) {
  return peer.extension[stream][width][0] == eight && peer.extension[stream][width][1] == sixteen;
}

void offersWhatLinuxDoes() {
  // iw's listing of the card at 5 GHz, but for bytes 6 and 9 of the PHY's, which there are 0x8c and
  // 0xfc: thresholds, where this has nominal padding.
  const uint8_t mac[] = {0x01, 0x78, 0x20, 0x8a, 0xc0, 0xab};
  const uint8_t phy[] = {0x0c, 0x3f, 0x4e, 0x09, 0xfd, 0x09, 0x8c, 0x16, 0x0f, 0xfc, 0x01};
  iwlmld_he_offer offer;
  iwlmld_he_fill_offer(&offer, 2);
  check(!memcmp(offer.mac, mac, sizeof(mac)), "MAC capabilities");
  for (size_t i = 0; i < sizeof(phy); ++i) {
    uint8_t expected = i == 6 ? 0x0c : i == 9 ? 0xbc : phy[i];
    check(offer.phy[i] == expected, "PHY capabilities");
  }
  check(offer.mcs == 0xfffa, "MCS 0 to 11 on two streams");

  iwlmld_he_fill_offer(&offer, 1);
  check(offer.mcs == 0xfffe, "MCS 0 to 11 on one stream");
  check(!(offer.phy[2] & 0x04) && offer.phy[5] == 0, "one antenna sends no STBC");
}

void readsAnAccessPoint() {
  iwlmld_he_peer peer = associate(join({kCapabilities, kOperation, kMuEdca}));
  for (int stream = 0; stream < IWLMLD_HE_STREAMS; ++stream) {
    for (int width = 0; width < 4; ++width) {
      check(extends(peer, stream, width, 7, 0), "16 us at 20 to 160 MHz");
    }
    check(extends(peer, stream, 4, 7, 7), "nothing at 320 MHz");
  }

  check(peer.has_mu_edca, "MU EDCA parameters");
  const uint8_t windows[IWLMLD_HE_CATEGORIES][2] = {{4, 10}, {4, 10}, {3, 4}, {2, 3}};
  for (int i = 0; i < IWLMLD_HE_CATEGORIES; ++i) {
    const auto &category = peer.mu_edca[i];
    check(category.ecwmin == windows[i][0] && category.ecwmax == windows[i][1], "MU EDCA windows");
    check(category.aifsn == 0 && category.time == 8, "MU EDCA AIFSN and timer");
  }

  const uint8_t *mac = kCapabilities.data() + 3;
  check(iwlmld_he_htc_flags(mac) == 0x31, "HT Control, buffer status and operating mode");
  check(iwlmld_he_rates(0xfffa, 0xffaa, 1) == 0xfff, "MCS 0 to 11, one stream");
  check(iwlmld_he_rates(0xfffa, 0xffaa, 2) == 0xfff, "MCS 0 to 11, two streams");
}

void takesTheSlowerSide() {
  check(iwlmld_he_rates(0xfffa, 0xfffc, 1) == 0xff, "theirs stops at MCS 7");
  check(iwlmld_he_rates(0xfffd, 0xfffe, 1) == 0x3ff, "ours stops at MCS 9");
  check(iwlmld_he_rates(0xfffa, 0xfffe, 2) == 0, "they receive one stream");
  check(iwlmld_he_rates(0xfffe, 0xfffa, 2) == 0, "we send one stream");
}

void readsNominalPadding() {
  auto padded = [](uint8_t byte9) {
    std::vector<uint8_t> element(kCapabilities.begin(), kCapabilities.begin() + 28);
    element[1] = 26;
    element[9 + 6] = 0x01;
    element[9 + 9] = byte9;
    return associate(element);
  };
  check(extends(padded(0x00), 0, 2, 7, 7), "no padding");
  check(extends(padded(0x40), 0, 2, 0, 7), "8 us");
  check(extends(padded(0x80), 1, 4, 7, 0), "16 us");
  check(extends(padded(0xc0), 0, 2, 7, 7), "a reserved value");
}

void followsBeacons() {
  iwlmld_he_peer peer = associate(join({kCapabilities, kMuEdca}));
  std::vector<uint8_t> beacon = join({kOperation, kMuEdca});
  check(!iwlmld_he_read_beacon(&peer, beacon.data(), beacon.size()), "the same parameters");
  // Its QoS Info, which the access point sets differently in beacons, is not a change.
  std::vector<uint8_t> counted = kMuEdca;
  counted[3] = 0x04;
  check(!iwlmld_he_read_beacon(&peer, counted.data(), counted.size()), "other QoS Info");
  std::vector<uint8_t> longer = kMuEdca;
  longer[6] = 0x10;
  check(iwlmld_he_read_beacon(&peer, longer.data(), longer.size()), "a longer timer");
  check(peer.mu_edca[0].time == 0x10 && peer.mu_edca[1].time == 8, "for best effort alone");
  check(extends(peer, 0, 0, 7, 0), "the packet extension stays");
}

// Every truncation, each in memory of its own size, so a sanitizer sees a read past the end.
void survivesTruncation() {
  std::vector<uint8_t> all = join({kCapabilities, kOperation, kMuEdca});
  for (size_t size = 0; size <= all.size(); ++size) {
    std::vector<uint8_t> part(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(size));
    part.shrink_to_fit();
    check(associate(part).has_mu_edca == (size == all.size()), "elements cut short");
  }
  for (size_t size = 1; size < kCapabilities.size() - 2; ++size) {
    std::vector<uint8_t> shorter(kCapabilities.begin(),
                                 kCapabilities.begin() + static_cast<std::ptrdiff_t>(size + 2));
    shorter[1] = static_cast<uint8_t>(size);
    shorter.shrink_to_fit();
    iwlmld_he_peer peer = associate(shorter);
    check(extends(peer, 1, 4, 7, 7), "capabilities cut short");
  }
  iwlmld_he_peer peer = associate({});
  check(!peer.has_mu_edca && extends(peer, 0, 0, 7, 7), "no elements");
}
} // namespace

int main() {
  offersWhatLinuxDoes();
  readsAnAccessPoint();
  takesTheSlowerSide();
  readsNominalPadding();
  followsBeacons();
  survivesTruncation();
  if (failures == 0) {
    std::printf("All 802.11ax tests passed.\n");
  }
  return failures != 0;
}
