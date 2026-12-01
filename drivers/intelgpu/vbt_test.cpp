/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Video BIOS Table tests
 *   Desktop Drivers
 **********************************************************/
#include "vbt.h"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace desktop::intel_gpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void put16(std::vector<uint8_t> &bytes, size_t at, uint16_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
}
void put32(std::vector<uint8_t> &bytes, size_t at, uint32_t value) {
  put16(bytes, at, static_cast<uint16_t>(value));
  put16(bytes, at + 2, static_cast<uint16_t>(value >> 16));
}

// A block for the BDB: its identifier, 16-bit size and contents.
void addBlock(std::vector<uint8_t> &bdb, uint8_t id, const std::vector<uint8_t> &contents) {
  bdb.push_back(id);
  bdb.push_back(static_cast<uint8_t>(contents.size()));
  bdb.push_back(static_cast<uint8_t>(contents.size() >> 8));
  bdb.insert(bdb.end(), contents.begin(), contents.end());
}

// The product identification the tests' EDID and panel entry 1 share: the XPS 13's panel's
// maker and product code, a made-up serial number, and a week and year.
const uint8_t kProduct[10] = {0x4d, 0x10, 0xdd, 0x15, 0x01, 0x02, 0x03, 0x04, 0x04, 0x24};

// A VBT laid out as the XPS 13's is (BDB 266, no LFP data pointers, the panel chosen by PNP ID),
// with its values for entry 1 and other values for entry 0, so a wrong entry shows.
std::vector<uint8_t> makeVbt(uint8_t panelType = 0xff) {
  std::vector<uint8_t> bdb(22);
  std::memcpy(bdb.data(), "BIOS_DATA_BLOCK ", 16);
  put16(bdb, 0x10, 266);
  put16(bdb, 0x12, 22);

  // A MIPI sequence block of version 3, whose 16-bit size is wrong, to be walked past by its own.
  {
    std::vector<uint8_t> mipi(12, 0);
    mipi[0] = 3;
    put32(mipi, 1, static_cast<uint32_t>(mipi.size()));
    bdb.push_back(53);
    bdb.push_back(0xff);
    bdb.push_back(0xff);
    bdb.insert(bdb.end(), mipi.begin(), mipi.end());
  }

  // General definitions: a child-size of 44, an empty child, then the eDP child on DP-A, AUX A.
  {
    std::vector<uint8_t> general(5 + 2 * 44, 0);
    general[4] = 44;
    auto child = 5 + 44;
    put16(general, child, 0x0008);
    put16(general, child + 2, 0x1806);
    general[child + 16] = 10;
    general[child + 25] = 0x40;
    general[child + 38] = 3;             // HBR2
    put32(general, child + 40, 1u << 7); // rejects 6.75
    addBlock(bdb, 2, general);
  }

  // eDP: entry 0's power sequence is other values, entry 1's the XPS 13's.
  {
    std::vector<uint8_t> edp(862, 0);
    for (size_t at = 0; at < 10; at += 2) {
      put16(edp, at, 1);
    }
    put16(edp, 10, 2000);
    put16(edp, 12, 10);
    put16(edp, 14, 2000);
    put16(edp, 16, 500);
    put16(edp, 18, 5000);
    put16(edp, 796 + 2, 21600); // 4.32 Gbps
    addBlock(bdb, 27, edp);
  }

  addBlock(bdb, 40, {panelType, 3});

  // LFP data: 16 entries of 66 bytes, entry 1 with the product, entry 2 with it but no date.
  {
    std::vector<uint8_t> data(16 * (66 + 13), 0);
    std::memcpy(&data[66 + 56], kProduct, sizeof(kProduct));
    addBlock(bdb, 42, data);
  }

  // LFP backlight: entry 1 a PWM at 200 Hz with a minimum of 6, entry 0 none.
  {
    std::vector<uint8_t> backlight(305, 0);
    backlight[0] = 6;
    backlight[1 + 6] = 2;
    put16(backlight, 1 + 6 + 1, 200);
    backlight[113 + 1] = 2;
    put16(backlight, 193 + 4, 6);
    backlight[257 + 1] = 8;
    addBlock(bdb, 43, backlight);
  }
  put16(bdb, 0x14, static_cast<uint16_t>(bdb.size()));

  std::vector<uint8_t> vbt(48, 0);
  std::memcpy(vbt.data(), "$VBT PANTHERLAKE    ", 20);
  put16(vbt, 0x14, 100);
  put16(vbt, 0x16, 48);
  put32(vbt, 0x1c, 48);
  vbt.insert(vbt.end(), bdb.begin(), bdb.end());
  put16(vbt, 0x18, static_cast<uint16_t>(vbt.size()));
  // The region holding it is larger than the VBT, as the XPS 13's is.
  vbt.resize(vbt.size() + 64, 0);
  return vbt;
}

std::vector<uint8_t> makeEdid(bool dated = true) {
  std::vector<uint8_t> edid(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  std::memcpy(edid.data(), header, sizeof(header));
  std::memcpy(&edid[8], kProduct, sizeof(kProduct));
  if (!dated) {
    edid[16] = 0;
    edid[17] = 0;
  }
  return edid;
}
} // namespace

int main() {
  // The OpRegion: version 3.2 with an ASLE mailbox whose RVDA puts the VBT just past it, as the
  // XPS 13's does; and one without RVDA, whose VBT is in mailbox 4.
  {
    std::vector<uint8_t> region(vbt::kOpRegionSize, 0);
    std::memcpy(region.data(), vbt::kOpRegionSignature, 16);
    region[0x17] = 3;
    region[0x16] = 2;
    put32(region, 0x58, 0x3d);
    put32(region, 0x3ba, 0x2000);
    put32(region, 0x3c2, 0x1e00);
    auto found = vbt::locate(region);
    check("RVDA locates the VBT", found && (found->kind == vbt::Location::Kind::kRelative) &&
                                      (found->offset == 0x2000) && (found->size == 0x1e00));
    region[0x17] = 2;
    region[0x16] = 0;
    found = vbt::locate(region);
    check("OpRegion 2.0's RVDA is physical",
          found && (found->kind == vbt::Location::Kind::kPhysical));
    put32(region, 0x3ba, 0);
    found = vbt::locate(region);
    check("without RVDA, mailbox 4 up to the extended ASLE mailbox",
          found && (found->kind == vbt::Location::Kind::kMailbox) && (found->offset == 0x400) &&
              (found->size == 0x1800));
    region[0] = 'X';
    check("a wrong signature is no OpRegion", !vbt::locate(region));
  }

  auto bytes = makeVbt();
  check("the VBT is valid", vbt::valid(bytes).has_value());
  {
    auto truncated = bytes;
    truncated.resize(100);
    check("a VBT past its buffer is not", !vbt::valid(truncated));
  }

  // The panel by the EDID's PNP ID: entry 1's power sequence, backlight and the child's limits.
  {
    auto edid = makeEdid();
    auto panel = vbt::read(bytes, edid);
    check("the VBT reads", panel.has_value());
    if (panel) {
      check("the BDB version", panel->version == 266);
      check("entry 1 by PNP ID",
            (panel->index == 1) && !std::strcmp(panel->chosenBy, "the EDID's PNP ID"));
      check("the power sequence",
            (panel->power.powerUp == 2000) && (panel->power.backlightOn == 10) &&
                (panel->power.backlightOff == 2000) && (panel->power.powerDown == 500) &&
                (panel->power.powerCycle == 5000));
      check("the backlight", panel->backlight && (panel->backlight->pwmHz == 200) &&
                                 (panel->backlight->minimum == 6) &&
                                 (panel->backlight->controller == 0));
      check("the eDP child", panel->edp && (panel->port == 0) && (panel->aux == 0));
      check("the eDP block's rate limit is lower than the child's",
            panel->maxLinkRateKhz == 432000);
      check("the rejected rates", panel->rejectedRates == (1u << 7));
    }
  }

  // An EDID whose week and year differ still matches loosely only where the entry has none; this
  // entry has them, so nothing matches and entry 0, which has no backlight, is the default.
  {
    auto edid = makeEdid();
    edid[16] = 9;
    auto panel = vbt::read(bytes, edid);
    check("no match is entry 0", panel && (panel->index == 0) && !panel->backlight &&
                                     !std::strcmp(panel->chosenBy, "the default"));
  }

  // A VBT that names its panel type is taken at its word.
  {
    auto named = makeVbt(1);
    auto panel = vbt::read(named);
    check("a named panel type",
          panel && (panel->index == 1) && !std::strcmp(panel->chosenBy, "the VBT"));
  }

  if (failures) {
    printf("%d VBT check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
