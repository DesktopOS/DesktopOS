/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort dual-mode adaptors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <string>

namespace desktop::amdgpu {

// A dual-mode (DP++) adaptor's identification, the 32 bytes at I2C address 0x40 of a DisplayPort
// connector's DDC line, as Linux's drm_dp_dual_mode_helper.c reads them: an adaptor that passes
// TMDS, HDMI's or DVI's signaling, to a connector of its own, as the laptop's HDMI port is wired.
struct DualModeAdaptor {
  static constexpr uint8_t kAddress = 0x40;
  static constexpr size_t kSize = 32;

  // Type 1 passes TMDS clocks to 165 MHz; type 2 says how fast a clock it passes.
  unsigned type = 1;
  bool hdmi = false;
  uint32_t maxTmdsKhz = 165'000;
  // The IEEE OUI and the device's name, from a type 2 adaptor, as Parade's 001cf8 and "PS8209".
  uint32_t oui = 0;
  std::string device;

  // Nothing for bytes that identify no adaptor.
  static std::optional<DualModeAdaptor> parse(std::span<const uint8_t> bytes) {
    // The string an HDMI adaptor gives, the adaptor ID that says type 2 without the HAS_DPCD bit an
    // LSPCON adds, and where the OUI, the device's name and the clock limit are.
    static constexpr char kHdmiAdaptor[] = "DP-HDMI ADAPTOR\x04";
    constexpr size_t kIdAt = 0x10;
    constexpr uint8_t kType2 = 0xa0;
    constexpr uint8_t kTypeMask = 0xf7;
    constexpr size_t kOuiAt = 0x11;
    constexpr size_t kDeviceAt = 0x14;
    constexpr size_t kDeviceSize = 6;
    constexpr size_t kMaxTmdsAt = 0x1d;

    if (bytes.size() < kSize) {
      return std::nullopt;
    }
    DualModeAdaptor adaptor;
    adaptor.hdmi = memcmp(bytes.data(), kHdmiAdaptor, sizeof(kHdmiAdaptor) - 1) == 0;
    if ((bytes[kIdAt] & kTypeMask) == kType2) {
      adaptor.type = 2;
      adaptor.oui =
          (uint32_t{bytes[kOuiAt]} << 16) | (uint32_t{bytes[kOuiAt + 1]} << 8) | bytes[kOuiAt + 2];
      for (size_t index = 0; index < kDeviceSize; ++index) {
        auto byte = bytes[kDeviceAt + index];
        if ((byte >= 0x20) && (byte < 0x7f)) {
          adaptor.device += static_cast<char>(byte);
        }
      }
      while (!adaptor.device.empty() && (adaptor.device.back() == ' ')) {
        adaptor.device.pop_back();
      }
      // In units of 2.5 MHz, where zero and all ones say nothing.
      auto limit = bytes[kMaxTmdsAt];
      if (limit && (limit != 0xff)) {
        adaptor.maxTmdsKhz = limit * 2'500u;
      }
    } else if (!adaptor.hdmi) {
      // A type 1 adaptor need not say anything; one that gives neither the string nor a type is
      // taken for none.
      return std::nullopt;
    }
    return adaptor;
  }

  // As "Parade PS8209, a type 2 HDMI adaptor passing up to 600 MHz".
  std::string describe() const {
    std::string maker = (oui == 0x001cf8) ? "Parade " : "";
    std::string named = device.empty() ? std::string() : maker + device + ", ";
    char text[160];
    snprintf(text, sizeof(text), "%sa type %u %s adaptor passing up to %u MHz", named.c_str(), type,
             hdmi ? "HDMI" : "DVI", maxTmdsKhz / 1000);
    return text;
  }

  bool operator==(const DualModeAdaptor &) const = default;
};
} // namespace desktop::amdgpu
