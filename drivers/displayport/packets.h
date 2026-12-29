/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort secondary data packets
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <display/color.h>

// The packets that tell a DisplayPort display it is sent HDR10, which every display driver here
// fills alike and has its engine send each frame. Arithmetic only, so it is tested on the build
// machine (drivers/amdgpu/modeset_test.cpp). See HDR displays in services/color.md.
namespace desktop::dp {

// A packet's header and payload, as the link carries them.
struct Packet {
  std::array<uint8_t, 4> header{};
  std::array<uint8_t, 32> payload{};
};

// CTA-861.3's static metadata of type 1 for an HDR10 picture, which HDMI's InfoFrame and
// DisplayPort's packet both carry: that it is PQ, the primaries and white its colors stay within,
// the brightest and darkest it was made for and the brightest pixel in it, all what the display
// itself was read to take, since that is what the compositor fits every picture to. The brightest a
// whole frame is on average is zero, unknown.
inline constexpr size_t kHdrMetadataSize = 26;

inline std::array<uint8_t, kHdrMetadataSize> hdrMetadata(const display::color::HdrDisplay &hdr) {
  std::array<uint8_t, kHdrMetadataSize> bytes{};
  constexpr uint8_t kEotfPq = 2;
  bytes[0] = kEotfPq;
  size_t at = 2;
  auto put = [&bytes, &at](double value) {
    auto word = static_cast<uint16_t>(std::lround(std::clamp(value, 0.0, 65535.0)));
    bytes[at++] = static_cast<uint8_t>(word);
    bytes[at++] = static_cast<uint8_t>(word >> 8);
  };
  const auto &primaries = hdr.primaries;
  for (const auto &point : {primaries.red, primaries.green, primaries.blue, primaries.white}) {
    // In steps of 0.00002.
    put(point.x * 50000);
    put(point.y * 50000);
  }
  put(hdr.peak);
  // In steps of 0.0001 cd/m².
  put(hdr.black * 10000);
  put(hdr.peak);
  put(0);
  return bytes;
}

// The packet that carries it, as fill_hdr_info_packet and intel_dp_hdr_metadata_infoframe_sdp_pack
// lay it out: the InfoFrame's type and a secondary data packet's header, then its version and
// length ahead of the metadata.
inline Packet hdrPacket(const display::color::HdrDisplay &hdr) {
  Packet packet{.header = {0, 0x87, 0x1d, 0x13 << 2}, .payload = {1, kHdrMetadataSize}};
  std::ranges::copy(hdrMetadata(hdr), packet.payload.begin() + 2);
  return packet;
}

// The VSC packet, revision 5, that says how pixels of `bits` a color, 8 or 10, are encoded, and
// that their colors are BT.2020's, which the main stream attributes cannot: RGB in the full range,
// or YCbCr 4:2:2 in the limited one (mod_build_vsc_infopacket, drm_dp_vsc_sdp_pack).
inline Packet colorimetryPacket(unsigned bits, bool ycbcr422 = false) {
  constexpr uint8_t kLimitedRange = 0x80;
  Packet packet{.header = {0, 0x07, 0x05, 0x13}, .payload = {}};
  // The encoding, 0 for RGB or 2 for YCbCr 4:2:2, and BT.2020 among its colorimetries.
  packet.payload[16] = ycbcr422 ? 0x27 : 0x06;
  packet.payload[17] = static_cast<uint8_t>((bits == 10 ? 2 : 1) | (ycbcr422 ? kLimitedRange : 0));
  return packet;
}
} // namespace desktop::dp
