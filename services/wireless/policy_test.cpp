/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing a network to join
 *   Desktop Wireless Service
 **********************************************************/
#include "policy.h"

#include <cstdio>
#include <cstring>

// The rule the wireless service joins networks by, on the build machine: the strongest known
// network heard with the security it is known by, skipping those it is told to avoid and those not
// joined automatically; and the key's text form.
namespace {
using namespace desktop::wireless_service;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

Ssid named(const char *text) { return Ssid(text, text + strlen(text)); }

KnownNetwork known(const char *ssid, Security security = Security::kWpa2Personal) {
  KnownNetwork network;
  network.ssid = named(ssid);
  network.security = security;
  return network;
}

Heard heard(const char *ssid, int16_t signal, Security security = Security::kWpa2Personal) {
  return {named(ssid), signal, static_cast<uint8_t>(security)};
}
} // namespace

int main() {
  std::vector<KnownNetwork> networks = {known("Home"), known("Office"),
                                        known("Cafe", Security::kOpen)};

  check(choose(networks, {}, {}) == nullptr, "nothing heard chooses nothing");
  check(choose(networks, {heard("Elsewhere", -30)}, {}) == nullptr,
        "an unknown network is not chosen");

  const auto *chosen = choose(networks, {heard("Home", -70), heard("Office", -40)}, {});
  check(chosen == &networks[1], "the strongest known network is chosen");

  chosen = choose(networks, {heard("Home", -50), heard("Office", -50)}, {});
  check(chosen == &networks[0], "a tie goes to the earlier known network");

  chosen = choose(networks, {heard("Home", -80), heard("Home", -35), heard("Office", -50)}, {});
  check(chosen == &networks[0], "a network is as strong as its strongest access point");

  chosen = choose(networks, {heard("Home", -30, Security::kOpen), heard("Office", -60)}, {});
  check(chosen == &networks[1], "an open network named like a protected one is not chosen");

  chosen = choose(networks, {heard("Cafe", -30, Security::kWpa2Personal)}, {});
  check(chosen == nullptr, "a protected network named like an open one is not chosen");

  chosen = choose(networks, {heard("Home", -30), heard("Office", -60)}, {named("Home")});
  check(chosen == &networks[1], "an avoided network is passed over");

  networks[1].autoJoin = false;
  chosen = choose(networks, {heard("Office", -30), heard("Cafe", -60, Security::kOpen)}, {});
  check(chosen == &networks[2], "a network not joined automatically is passed over");

  std::array<uint8_t, 32> key{};
  for (size_t index = 0; index < key.size(); ++index) {
    key[index] = static_cast<uint8_t>(index * 9);
  }
  auto text = formatKey(key);
  std::array<uint8_t, 32> parsed{};
  check(text.size() == 64 && parseKey(text, parsed) && parsed == key,
        "a key survives its text form");
  check(parseKey("F42C6FC52DF0EBEF9EBB4B90B38A5F902E83FE1B135A70E23AED762E9710A12E", parsed) &&
            parsed[0] == 0xf4 && parsed[31] == 0x2e,
        "uppercase digits are read");
  check(!parseKey(text.substr(1), parsed), "63 digits are not a key");
  check(!parseKey(std::string(64, 'g'), parsed), "a non-digit is not a key");

  if (failures) {
    printf("%d wireless policy check(s) failed.\n", failures);
  }
  return failures ? 1 : 0;
}
