/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's UEFI SAR table tests
 **********************************************************/
#include "sar.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace desktop::iwlmld;

// The Dell XPS 13 DX13260's variables, captured under Linux on 2026-11-30 without efivarfs's
// leading attributes: SAR limits enabled, 12.5 dBm at 2.4 GHz and 9 to 11 dBm at 5 GHz; three
// geographic profiles that change nothing.
const uint8_t kWrds[] = {
    0x02, 0x01, 0x00, 0x00, 0x00, 0x64, 0x48, 0x48, 0x48, 0x4c, 0x4c, 0x4c, 0x4c,
    0x4c, 0x4c, 0x4c, 0x64, 0x58, 0x50, 0x50, 0x48, 0x48, 0x48, 0x48, 0x48, 0x48,
    0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
const uint8_t kWgds[] = {
    0x03, 0x03, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff,
    0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff,
    0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff,
    0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff,
    0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00,
};

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

void readsTheLaptopsTables() {
  iwlmld_sar sar{};
  check(readSarTable(kWrds, sizeof(kWrds), sar) == nullptr && sar.limited, "WRDS is used");
  const uint8_t chainA[] = {100, 72, 72, 72, 76, 76, 76, 76, 76, 76, 76};
  const uint8_t chainB[] = {100, 88, 80, 80, 72, 72, 72, 72, 72, 72, 72};
  check(!memcmp(sar.limits[0], chainA, sizeof(chainA)), "chain A's limits");
  check(!memcmp(sar.limits[1], chainB, sizeof(chainB)), "chain B's limits");

  check(readGeoTable(kWgds, sizeof(kWgds), sar) == nullptr, "WGDS is used");
  check(sar.geo_revision == 3 && sar.geo_profiles == 3, "three profiles at revision 3");
  for (const auto &profile : sar.geo) {
    for (const auto &band : profile) {
      check(band.max_tx_power == 255 && !band.chain_a && !band.chain_b, "offsets change nothing");
    }
  }
}

void refusesOthers() {
  iwlmld_sar sar{};
  check(readSarTable(kWrds, sizeof(kWrds) - 1, sar) && !sar.limited, "a short WRDS is refused");

  std::vector<uint8_t> wrds(kWrds, kWrds + sizeof(kWrds));
  wrds[0] = 1;
  check(readSarTable(wrds.data(), wrds.size(), sar) && !sar.limited,
        "another WRDS revision is refused");
  wrds[0] = 2;
  wrds[1] = 0;
  check(!readSarTable(wrds.data(), wrds.size(), sar) && !sar.limited,
        "a disabled WRDS limits nothing");

  std::vector<uint8_t> wgds(kWgds, kWgds + sizeof(kWgds));
  wgds[1] = 2;
  check(readGeoTable(wgds.data(), wgds.size(), sar) && !sar.geo_profiles,
        "two geographic profiles are refused");
  wgds[1] = 9;
  check(readGeoTable(wgds.data(), wgds.size(), sar) && !sar.geo_profiles,
        "nine geographic profiles are refused");
  check(readGeoTable(kWgds, sizeof(kWgds) - 1, sar) && !sar.geo_profiles,
        "a short WGDS is refused");
}
} // namespace

int main() {
  readsTheLaptopsTables();
  refusesOthers();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
