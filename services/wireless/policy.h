/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing a network to join
 *   Desktop Wireless Service
 **********************************************************/
#pragma once
#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

// Which known network a radio joins, among those a scan heard. Kept apart from the service so the
// rule is tested on the build machine. See drivers/wireless.md, The wireless service.
namespace desktop::wireless_service {

using Ssid = std::vector<uint8_t>;

// Wireless.Security's ordinals for the two the service can join.
enum class Security : uint8_t {
  kOpen = 0,
  kWpa2Personal = 2,
};

// A network from the system.wireless settings.
struct KnownNetwork {
  Ssid ssid;
  Security security = Security::kWpa2Personal;
  // The pairwise master key, for WPA2.
  std::array<uint8_t, 32> pmk{};
  bool hidden = false;
  bool autoJoin = true;
  // The channels (MHz) the network was last joined on, the latest first, which are scanned first.
  std::vector<uint16_t> frequencies;
};

// One access point a scan heard. `security` is Wireless.Security's ordinal, which may be one the
// service cannot join.
struct Heard {
  Ssid ssid;
  int16_t signal = 0;
  uint8_t security = 0;
};

// The known network to join: of those that join automatically, are not in `avoided`, and were heard
// offering the security they are known with, the one heard strongest, the earlier in `known` on a
// tie. An access point offering other security under a known name is never chosen, so an open
// network cannot stand in for a protected one. Null when none qualifies.
const KnownNetwork *choose(const std::vector<KnownNetwork> &known, const std::vector<Heard> &heard,
                           const std::set<Ssid> &avoided);

// The 32-byte key a WPA2 passphrase stands for, given as 64 hexadecimal digits. False if it is not.
bool parseKey(const std::string &text, std::array<uint8_t, 32> &key);

// The key as 64 lowercase hexadecimal digits.
std::string formatKey(const std::array<uint8_t, 32> &key);
} // namespace desktop::wireless_service
