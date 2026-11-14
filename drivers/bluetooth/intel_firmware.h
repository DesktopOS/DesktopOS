/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Bluetooth firmware files
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::bluetooth::intel {
// How an Intel bootloader takes an .sfi file (intel.cpp): as Secure Send fragments, each a type and
// a run of the file. Kept apart from the transport, so the build machine tests it.
struct Fragment {
  uint8_t type = 0;
  size_t offset = 0;
  size_t length = 0;

  bool operator==(const Fragment &) const = default;
};

struct Plan {
  std::vector<Fragment> fragments;

  // Where Intel Reset boots the firmware, from the file's Write Boot Params command, and the
  // firmware's build, week and year from the same command.
  uint32_t bootAddress = 0;
  uint8_t build = 0;
  uint8_t week = 0;
  uint8_t year = 0;
};

// The RSA header before the commands: a 128-byte CSS header, a 256-byte public key and a 256-byte
// signature, with four bytes between the key and the signature that are not sent. Each part goes
// as fragments of its own type, split at kLongestFragment as Linux's btintel splits them; FreeBSD's
// iwmbtfw sends the key and signature in halves instead.
inline constexpr size_t kRsaHeader = 644;
inline constexpr size_t kCssVersionAt = 8;
inline constexpr uint32_t kCssVersionRsa = 0x00010000;
inline constexpr size_t kCssHeader = 0x80;
inline constexpr size_t kPublicKey = 0x100;
inline constexpr size_t kSignatureAt = 0x184;
inline constexpr size_t kSignature = 0x100;
inline constexpr uint8_t kFragmentCss = 0x00;
inline constexpr uint8_t kFragmentData = 0x01;
inline constexpr uint8_t kFragmentSignature = 0x02;
inline constexpr uint8_t kFragmentPublicKey = 0x03;

// Secure Send carries at most 252 bytes of the file a command.
inline constexpr size_t kLongestFragment = 252;

inline constexpr uint16_t kWriteBootParams = 0xfc0e;

inline uint32_t little32(const uint8_t *bytes) {
  return bytes[0] | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) |
         (uint32_t{bytes[3]} << 24);
}

// The fragments for an .sfi file with an RSA header: the header's, then the firmware's commands in
// runs whose length is a multiple of four, as Secure Send requires, split at kLongestFragment. The
// file pads with no-op commands so that runs line up. Nothing for a file without an RSA header, one
// that ends partway through a command or a run, or one without Write Boot Params.
inline std::optional<Plan> plan(const std::vector<uint8_t> &file) {
  if ((file.size() < kRsaHeader) || (little32(file.data() + kCssVersionAt) != kCssVersionRsa)) {
    return std::nullopt;
  }
  Plan made;
  auto send = [&](uint8_t type, size_t offset, size_t length) {
    while (length) {
      auto fragment = length < kLongestFragment ? length : kLongestFragment;
      made.fragments.push_back({type, offset, fragment});
      offset += fragment;
      length -= fragment;
    }
  };
  send(kFragmentCss, 0, kCssHeader);
  send(kFragmentPublicKey, kCssHeader, kPublicKey);
  send(kFragmentSignature, kSignatureAt, kSignature);

  bool booted = false;
  size_t at = kRsaHeader;
  size_t run = 0;
  while (at + run + 3 <= file.size()) {
    const auto *command = file.data() + at + run;
    auto opcode = static_cast<uint16_t>(command[0] | (command[1] << 8));
    size_t length = command[2];
    if (at + run + 3 + length > file.size()) {
      return std::nullopt;
    }
    if ((opcode == kWriteBootParams) && (length >= 7)) {
      made.bootAddress = little32(command + 3);
      made.build = command[7];
      made.week = command[8];
      made.year = command[9];
      booted = true;
    }
    run += 3 + length;
    if (!(run % 4)) {
      send(kFragmentData, at, run);
      at += run;
      run = 0;
    }
  }
  if ((at != file.size()) || !booted) {
    return std::nullopt;
  }
  return made;
}
} // namespace desktop::bluetooth::intel
