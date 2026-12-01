/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Video BIOS Table
 *   Desktop Drivers
 **********************************************************/
#include "vbt.h"

#include <algorithm>
#include <cstring>
#include <vector>

// Offsets and the order of the checks follow Linux's intel_opregion.c and intel_bios.c (MIT), as
// intel_vbt_defs.h lays the blocks out.
namespace desktop::intel_gpu::vbt {
namespace {
uint16_t u16(std::span<const uint8_t> bytes, size_t at) {
  return (at + 2 <= bytes.size()) ? static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8)) : 0;
}
uint32_t u32(std::span<const uint8_t> bytes, size_t at) {
  return (at + 4 <= bytes.size())
             ? (uint32_t{u16(bytes, at)} | (uint32_t{u16(bytes, at + 2)} << 16))
             : 0;
}
uint64_t u64(std::span<const uint8_t> bytes, size_t at) {
  return uint64_t{u32(bytes, at)} | (uint64_t{u32(bytes, at + 4)} << 32);
}
uint8_t u8(std::span<const uint8_t> bytes, size_t at) {
  return (at < bytes.size()) ? bytes[at] : 0;
}

// The OpRegion: its version, its mailboxes, and the ASLE mailbox's raw VBT address and size.
constexpr size_t kVersionMinor = 0x16;
constexpr size_t kVersionMajor = 0x17;
constexpr size_t kMailboxes = 0x58;
constexpr uint32_t kMailboxAsle = 1u << 2;
constexpr uint32_t kMailboxAsleExtended = 1u << 4;
constexpr size_t kRawVbtAddress = 0x3ba;
constexpr size_t kRawVbtSize = 0x3c2;
constexpr size_t kMailbox4 = 0x400;
constexpr size_t kMailbox5 = 0x1c00;

// The VBT header and the BIOS data block's.
constexpr size_t kVbtHeaderSize = 48;
constexpr size_t kVbtSize = 0x18;
constexpr size_t kBdbOffset = 0x1c;
constexpr size_t kBdbHeaderSize = 22;
constexpr size_t kBdbVersion = 0x10;
constexpr size_t kBdbHeaderLength = 0x12;
constexpr size_t kBdbSize = 0x14;

// Block identifiers.
constexpr uint8_t kGeneralDefinitions = 2;
constexpr uint8_t kEdp = 27;
constexpr uint8_t kLfpOptions = 40;
constexpr uint8_t kLfpDataPointers = 41;
constexpr uint8_t kLfpData = 42;
constexpr uint8_t kLfpBacklight = 43;
constexpr uint8_t kMipiSequence = 53;

// A block's contents, as find_raw_section finds the first with `id`: a MIPI sequence block of
// version 3 or later gives its size in its own 32 bits, which the walk must use to pass it.
std::span<const uint8_t> block(std::span<const uint8_t> bdb, uint8_t id) {
  size_t at = u16(bdb, kBdbHeaderLength);
  auto size = u16(bdb, kBdbSize);
  while (at + 3 < size) {
    auto found = bdb[at];
    size_t length = u16(bdb, at + 1);
    if ((found == kMipiSequence) && (u8(bdb, at + 3) >= 3)) {
      length = u32(bdb, at + 4);
    }
    at += 3;
    if (at + length > size) {
      return {};
    }
    if (found == id) {
      return bdb.subspan(at, length);
    }
    at += length;
  }
  return {};
}

// The panel entries' product identifications in the LFP data block: through the LFP data pointers
// block where there is one, and otherwise at the fixed stride generate_lfp_data_ptrs assumes, 66
// bytes an entry with the identification 56 bytes in.
std::span<const uint8_t> pnpId(std::span<const uint8_t> bdb, unsigned entry) {
  constexpr size_t kEntries = 16;
  constexpr size_t kIdSize = 10;
  auto data = block(bdb, kLfpData);
  if (data.empty()) {
    return {};
  }
  auto pointers = block(bdb, kLfpDataPointers);
  if (!pointers.empty()) {
    // lvds_lfp_data_ptrs: a count, then per entry three (offset, size) pairs: fp timing, DTD and
    // PNP ID, offsets from the BDB's start.
    constexpr size_t kEntrySize = 9;
    if (entry >= u8(pointers, 0)) {
      return {};
    }
    auto base = 1 + entry * kEntrySize + 6;
    size_t offset = u16(pointers, base);
    auto start = static_cast<size_t>(data.data() - bdb.data());
    if ((offset < start) || (offset + kIdSize > start + data.size())) {
      return {};
    }
    return bdb.subspan(offset, kIdSize);
  }
  constexpr size_t kStride = 66;
  constexpr size_t kAt = 56;
  if ((entry >= kEntries) || (data.size() < kEntries * kStride)) {
    return {};
  }
  return data.subspan(entry * kStride + kAt, kIdSize);
}

// get_panel_type: the LFP options block's panel type where it names one, and where it asks for a
// match by PNP ID, the entry with the EDID's product identification, exactly or but for the week
// and year.
void choosePanel(std::span<const uint8_t> bdb, std::span<const uint8_t> edid, Panel &panel) {
  constexpr uint8_t kByPnpId = 0xff;
  constexpr unsigned kEntries = 16;
  auto options = block(bdb, kLfpOptions);
  auto type = u8(options, 0);
  if (!options.empty() && (type < kEntries)) {
    panel.index = type;
    panel.chosenBy = "the VBT";
    return;
  }
  if (options.empty() || (type != kByPnpId) || (edid.size() < 18)) {
    return;
  }
  auto product = edid.subspan(8, 10);
  for (auto loose : {false, true}) {
    for (unsigned entry = 0; entry < kEntries; ++entry) {
      auto id = pnpId(bdb, entry);
      if (id.empty()) {
        continue;
      }
      auto compared = loose ? 8 : 10;
      if (std::equal(id.begin(), id.begin() + compared, product.begin()) &&
          (!loose || ((id[8] == 0) && (id[9] == 0)))) {
        panel.index = entry;
        panel.chosenBy = "the EDID's PNP ID";
        return;
      }
    }
  }
}

// The child devices in the general definitions block, for the eDP one: its DDI port from the DVO
// port, its AUX channel, its DisplayPort rate limit and the eDP rates it rejects.
void readChild(std::span<const uint8_t> bdb, uint16_t version, Panel &panel) {
  constexpr size_t kChildSize = 4;
  constexpr size_t kChildren = 5;
  constexpr size_t kDeviceType = 2;
  constexpr size_t kDvoPort = 16;
  constexpr size_t kAuxChannel = 25;
  constexpr size_t kMaxLinkRate = 38;
  constexpr size_t kRateOverride = 40;
  constexpr uint16_t kDisplayPort = 1u << 2;
  constexpr uint16_t kInternal = 1u << 12;
  // dvo_port_to_port for display 13 and later: DP-A and HDMI-A are port A.
  constexpr uint8_t kDvoHdmiA = 0;
  constexpr uint8_t kDvoDpA = 10;
  // aux_ch_map for display 13 and later: 0x40 is A.
  constexpr uint8_t kAuxA = 0x40;
  constexpr uint32_t kMaxRates[] = {0, 162000, 270000, 540000, 810000, 1000000, 1350000, 2000000};

  auto general = block(bdb, kGeneralDefinitions);
  size_t size = u8(general, kChildSize);
  if (size < 33) {
    return;
  }
  for (size_t at = kChildren; at + size <= general.size(); at += size) {
    auto child = general.subspan(at, size);
    auto type = u16(child, kDeviceType);
    if (!type || ((type & (kDisplayPort | kInternal)) != (kDisplayPort | kInternal))) {
      continue;
    }
    panel.edp = true;
    auto dvo = u8(child, kDvoPort);
    panel.port = ((dvo == kDvoDpA) || (dvo == kDvoHdmiA)) ? 0 : dvo;
    auto aux = u8(child, kAuxChannel);
    panel.aux = (aux == kAuxA) ? 0 : aux;
    if (version >= 230) {
      panel.maxLinkRateKhz = kMaxRates[u8(child, kMaxLinkRate) & 0x7];
    }
    if (version >= 263) {
      auto rejected = static_cast<uint16_t>(u32(child, kRateOverride) & 0xfff);
      // All twelve set rejects none, as Linux takes it.
      panel.rejectedRates = (rejected == 0xfff) ? 0 : rejected;
    }
    return;
  }
}

// The eDP block: the panel's power sequence, and its link rate limit.
void readEdp(std::span<const uint8_t> bdb, uint16_t version, Panel &panel) {
  constexpr size_t kPowerSequences = 0;
  constexpr size_t kPowerSequenceSize = 10;
  constexpr size_t kMaxPortLinkRate = 796;
  auto edp = block(bdb, kEdp);
  if (edp.empty()) {
    return;
  }
  auto at = kPowerSequences + panel.index * kPowerSequenceSize;
  panel.power = {.powerUp = u16(edp, at),
                 .backlightOn = u16(edp, at + 2),
                 .backlightOff = u16(edp, at + 4),
                 .powerDown = u16(edp, at + 6),
                 .powerCycle = u16(edp, at + 8)};
  if (version >= 244) {
    auto limit = uint32_t{u16(edp, kMaxPortLinkRate + 2 * panel.index)} * 20;
    if (limit && (!panel.maxLinkRateKhz || (limit < panel.maxLinkRateKhz))) {
      panel.maxLinkRateKhz = limit;
    }
  }
}

// The LFP backlight block, as parse_lfp_backlight reads it.
void readBacklight(std::span<const uint8_t> bdb, uint16_t version, Panel &panel) {
  constexpr uint8_t kEntrySize = 6;
  constexpr uint8_t kPwm = 2;
  constexpr size_t kControl = 113;
  constexpr size_t kMinimumLevel = 193;
  constexpr size_t kPrecision = 257;
  auto backlight = block(bdb, kLfpBacklight);
  if (backlight.empty() || (u8(backlight, 0) != kEntrySize)) {
    return;
  }
  auto entry = 1 + panel.index * kEntrySize;
  if ((u8(backlight, entry) & 0x3) != kPwm) {
    return;
  }
  Panel::Backlight result;
  auto hz = u16(backlight, entry + 1);
  result.pwmHz = hz ? hz : 200;
  if (version >= 191) {
    auto control = u8(backlight, kControl + panel.index);
    if ((control & 0xf) != kPwm) {
      return;
    }
    result.controller = control >> 4;
  }
  if (version >= 234) {
    uint32_t minimum = u16(backlight, kMinimumLevel + 4 * panel.index);
    auto scaled =
        (version >= 236) ? (u8(backlight, kPrecision + panel.index) == 16) : (minimum > 255);
    result.minimum = scaled ? minimum / 255 : minimum;
  } else {
    result.minimum = u8(backlight, entry + 3);
  }
  panel.backlight = result;
}
} // namespace

std::optional<Location> locate(std::span<const uint8_t> opRegion) {
  if ((opRegion.size() < kOpRegionSize) ||
      std::memcmp(opRegion.data(), kOpRegionSignature, sizeof(kOpRegionSignature) - 1)) {
    return std::nullopt;
  }
  auto major = opRegion[kVersionMajor];
  auto minor = opRegion[kVersionMinor];
  auto mailboxes = u32(opRegion, kMailboxes);
  auto address = u64(opRegion, kRawVbtAddress);
  auto size = u32(opRegion, kRawVbtSize);
  if ((major >= 2) && (mailboxes & kMailboxAsle) && address && size) {
    auto kind =
        ((major == 2) && (minor == 0)) ? Location::Kind::kPhysical : Location::Kind::kRelative;
    return Location{kind, address, size};
  }
  auto end = (mailboxes & kMailboxAsleExtended) ? kMailbox5 : kOpRegionSize;
  return Location{Location::Kind::kMailbox, kMailbox4, end - kMailbox4};
}

std::optional<size_t> valid(std::span<const uint8_t> bytes) {
  if ((bytes.size() < kVbtHeaderSize) || std::memcmp(bytes.data(), "$VBT", 4)) {
    return std::nullopt;
  }
  size_t size = u16(bytes, kVbtSize);
  size_t bdb = u32(bytes, kBdbOffset);
  if ((size > bytes.size()) || (bdb + kBdbHeaderSize > size) ||
      (bdb + u16(bytes, bdb + kBdbSize) > size)) {
    return std::nullopt;
  }
  return size;
}

std::optional<Panel> read(std::span<const uint8_t> vbt, std::span<const uint8_t> edid) {
  auto size = valid(vbt);
  if (!size) {
    return std::nullopt;
  }
  vbt = vbt.first(*size);
  size_t at = u32(vbt, kBdbOffset);
  auto bdb = vbt.subspan(at, u16(vbt, at + kBdbSize));
  Panel panel;
  panel.version = u16(bdb, kBdbVersion);
  choosePanel(bdb, edid, panel);
  readChild(bdb, panel.version, panel);
  readEdp(bdb, panel.version, panel);
  readBacklight(bdb, panel.version, panel);
  return panel;
}
} // namespace desktop::intel_gpu::vbt
