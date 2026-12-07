/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Merging TCP acknowledgments
 *   Desktop Network Service
 **********************************************************/
#include "acknowledgments.h"

#include <cstddef>
#include <cstring>
#include <optional>

namespace desktop::network {
namespace {
constexpr size_t kEthernetHeader = 14;
constexpr size_t kIpv4Header = 20;
constexpr size_t kIpv6Header = 40;
constexpr size_t kTcpHeader = 20;
constexpr uint8_t kTcp = 6;
constexpr uint8_t kAck = 0x10;

uint16_t read16(const uint8_t *bytes) { return static_cast<uint16_t>(bytes[0] << 8 | bytes[1]); }

uint32_t read32(const uint8_t *bytes) { return uint32_t{read16(bytes)} << 16 | read16(bytes + 2); }

// Where the parts of a TCP segment are in its frame. Only the first fragment of an IPv4 packet has
// a TCP header, so fragments are not segments here, and neither are packets with IPv4 options or
// IPv6 extension headers, which lwIP does not put on TCP.
struct Segment {
  const uint8_t *addresses;
  size_t addressesLength;
  const uint8_t *tcp;
  // The TCP header and data, as the IP header gives it: a short frame may be padded.
  size_t length;
};

std::optional<Segment> segmentOf(std::span<const uint8_t> frame) {
  if (frame.size() < kEthernetHeader + kIpv4Header + kTcpHeader) {
    return std::nullopt;
  }

  const auto *ip = frame.data() + kEthernetHeader;
  Segment segment;
  size_t header;
  switch (read16(frame.data() + kEthernetHeader - 2)) {
  case 0x0800:
    if (ip[0] != 0x45 || (read16(ip + 6) & 0x3fff) || ip[9] != kTcp ||
        read16(ip + 2) < kIpv4Header) {
      return std::nullopt;
    }
    header = kIpv4Header;
    segment = {ip + 12, 8, ip + header, read16(ip + 2) - header};
    break;
  case 0x86dd:
    if (ip[6] != kTcp) {
      return std::nullopt;
    }
    header = kIpv6Header;
    segment = {ip + 8, 32, ip + header, read16(ip + 4)};
    break;
  default:
    return std::nullopt;
  }

  if (segment.length < kTcpHeader || kEthernetHeader + header + segment.length > frame.size()) {
    return std::nullopt;
  }
  return segment;
}

bool isPlain(const Segment &segment) {
  return segment.length == kTcpHeader && segment.tcp[12] == (kTcpHeader / 4) << 4 &&
         segment.tcp[13] == kAck;
}
} // namespace

bool isPlainAcknowledgment(std::span<const uint8_t> frame) {
  auto segment = segmentOf(frame);
  return segment && isPlain(*segment);
}

Supersedes supersedes(std::span<const uint8_t> newer, std::span<const uint8_t> older) {
  auto next = segmentOf(newer);
  auto waiting = segmentOf(older);

  // One connection: the same addresses and ports.
  if (!next || !waiting || next->addressesLength != waiting->addressesLength ||
      memcmp(next->addresses, waiting->addresses, next->addressesLength) ||
      memcmp(next->tcp, waiting->tcp, 4)) {
    return Supersedes::kUnrelated;
  }

  // To the same router as well, or the frames may take different paths.
  auto advanced = read32(next->tcp + 8) - read32(waiting->tcp + 8);
  return isPlain(*next) && isPlain(*waiting) &&
                 !memcmp(newer.data(), older.data(), kEthernetHeader) && advanced &&
                 advanced < 0x80000000
             ? Supersedes::kYes
             : Supersedes::kNo;
}
} // namespace desktop::network
