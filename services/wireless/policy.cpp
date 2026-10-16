/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing a network to join
 *   Desktop Wireless Service
 **********************************************************/
#include "policy.h"

namespace desktop::wireless_service {

const KnownNetwork *choose(const std::vector<KnownNetwork> &known, const std::vector<Heard> &heard,
                           const std::set<Ssid> &avoided) {
  const KnownNetwork *chosen = nullptr;
  int16_t strongest = 0;
  for (const auto &network : known) {
    if (!network.autoJoin || avoided.contains(network.ssid)) {
      continue;
    }
    for (const auto &access : heard) {
      if (access.ssid != network.ssid ||
          access.security != static_cast<uint8_t>(network.security)) {
        continue;
      }
      if (!chosen || access.signal > strongest) {
        chosen = &network;
        strongest = access.signal;
      }
    }
  }
  return chosen;
}

bool parseKey(const std::string &text, std::array<uint8_t, 32> &key) {
  if (text.size() != key.size() * 2) {
    return false;
  }
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return -1;
  };
  for (size_t index = 0; index < key.size(); ++index) {
    auto high = digit(text[index * 2]);
    auto low = digit(text[index * 2 + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    key[index] = static_cast<uint8_t>(high << 4 | low);
  }
  return true;
}

std::string formatKey(const std::array<uint8_t, 32> &key) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (auto byte : key) {
    text += kDigits[byte >> 4];
    text += kDigits[byte & 15];
  }
  return text;
}
} // namespace desktop::wireless_service
