/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Broadcom Bluetooth controller is set up with
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's hci_bcm4377.c, under its MIT license.
 * Copyright (C) The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Which of the firmware's files a controller takes, the commands that give it its calibration once
// the firmware runs, and what it gets wrong. Kept apart from the transport so it can be tested on
// the build machine. See drivers/bluetooth.md#the-broadcom-transport.
namespace desktop::bluetooth::broadcom {
// What the chip's one-time programmable memory says it is: its step, in lower case, and whose
// antennas the board has.
struct Chip {
  std::string stepping;
  std::string vendor;
};

// How much of that memory there is to read.
constexpr size_t kOtpSize = 0xe0;

// The value of a one-letter parameter in text such as "s=C2 m=3.2". Nothing if the text has none,
// or is not such text.
inline std::optional<std::string> parameter(std::string_view text, char tag) {
  constexpr size_t kLongest = 15;
  std::optional<std::string> found;
  for (;;) {
    text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
    if (text.empty()) {
      return found;
    }
    if ((text.size() < 2) || (text[1] != '=')) {
      return std::nullopt;
    }
    auto value = text.substr(2, text.find(' ', 2) - 2);
    if (value.size() > kLongest) {
      return std::nullopt;
    }
    if (text[0] == tag) {
      found = value;
    }
    text.remove_prefix(2 + value.size());
  }
}

// Reads that memory: records of a type, a length and contents, of which the system vendor's has
// the chip's parameters and then the board's, as text.
inline std::optional<Chip> readOtp(std::span<const uint8_t> otp) {
  constexpr uint8_t kSystemVendor = 0x15;
  constexpr std::array<uint8_t, 4> kVendorHeader = {0x08, 0x00, 0x00, 0x00};
  for (size_t at = 0; at + 2 <= otp.size();) {
    auto type = otp[at];
    size_t length = otp[at + 1];
    at += 2;
    if (!type || (length > otp.size() - at)) {
      break;
    }
    auto record = otp.subspan(at, length);
    at += length;
    if ((type != kSystemVendor) || (length < kVendorHeader.size()) ||
        !std::equal(kVendorHeader.begin(), kVendorHeader.end(), record.begin())) {
      continue;
    }
    std::string_view text(reinterpret_cast<const char *>(record.data()), record.size());
    text.remove_prefix(kVendorHeader.size());
    auto first = text.find('\0');
    auto second = (first != text.npos) ? text.find('\0', first + 1) : text.npos;
    if (second == text.npos) {
      continue;
    }
    auto stepping = parameter(text.substr(0, first), 's');
    auto vendor = parameter(text.substr(first + 1, second - first - 1), 'V');
    if (stepping && vendor && !stepping->empty() && !vendor->empty()) {
      std::transform(stepping->begin(), stepping->end(), stepping->begin(), [](char letter) {
        return ((letter >= 'A') && (letter <= 'Z')) ? static_cast<char>(letter - 'A' + 'a')
                                                    : letter;
      });
      return Chip{*stepping, *vendor};
    }
  }
  return std::nullopt;
}

// The names a file of this chip's may have, the first for its antennas as well.
inline std::array<std::string, 2> fileNames(uint16_t chip, const Chip &otp, std::string_view board,
                                            std::string_view suffix) {
  constexpr char kDigits[] = "0123456789abcdef";
  std::string name = "brcm/brcmbt";
  for (int shift = 12; shift >= 0; shift -= 4) {
    name += kDigits[(chip >> shift) & 0xf];
  }
  name += otp.stepping + "-" + std::string(board);
  return {name + "-" + otp.vendor + "." + std::string(suffix), name + "." + std::string(suffix)};
}

// An HCI command: its opcode, the length of its parameters, and those.
inline std::vector<uint8_t> command(uint16_t opcode, std::span<const uint8_t> parameters = {}) {
  std::vector<uint8_t> packet = {static_cast<uint8_t>(opcode), static_cast<uint8_t>(opcode >> 8),
                                 static_cast<uint8_t>(parameters.size())};
  packet.insert(packet.end(), parameters.begin(), parameters.end());
  return packet;
}

// The commands that send `data` in blocks of `block` bytes, the last filled up with zeroes, each
// after `before` and how many blocks are still to come.
inline std::vector<std::vector<uint8_t>> blocks(uint16_t opcode, std::span<const uint8_t> before,
                                                std::span<const uint8_t> data, size_t block) {
  std::vector<std::vector<uint8_t>> commands;
  auto count = (data.size() + block - 1) / block;
  for (size_t i = 0; i < count; ++i) {
    std::vector<uint8_t> parameters(before.begin(), before.end());
    auto left = count - i - 1;
    parameters.push_back(static_cast<uint8_t>(left));
    parameters.push_back(static_cast<uint8_t>(left >> 8));
    auto part = data.subspan(i * block, std::min(block, data.size() - i * block));
    parameters.insert(parameters.end(), part.begin(), part.end());
    parameters.resize(before.size() + 2 + block);
    commands.push_back(command(opcode, parameters));
  }
  return commands;
}

// The calibration Apple measured for this Mac's radio, and the settings for its board, which are
// the firmware's second file.
inline std::vector<std::vector<uint8_t>> calibrationCommands(std::span<const uint8_t> data) {
  constexpr uint8_t kBefore[] = {0x03};
  return blocks(0xfd97, kBefore, data, 0xe6);
}
inline std::vector<std::vector<uint8_t>> boardCommands(std::span<const uint8_t> data) {
  return blocks(0xfe0d, {}, data, 0xcf);
}

constexpr uint16_t kReadAddress = 0x1009;
constexpr uint16_t kWriteAddress = 0xfc01;
constexpr size_t kAddressSize = 6;

// Whether an address, its least significant byte first as HCI has it, is the one every such chip
// has until it is told its own.
inline bool isDefaultAddress(uint16_t chip, std::span<const uint8_t> address) {
  return (address.size() == kAddressSize) && (address[0] == 0x93) && (address[1] == 0x76) &&
         (address[2] == 0x00) && (address[4] == static_cast<uint8_t>(chip)) &&
         (address[5] == static_cast<uint8_t>(chip >> 8));
}

// Puts right, in an event, what the controller gets wrong. It says it has LE Coded, which does not
// work, and it puts flags of its own in the reserved bits of the PHYs in an extended advertising
// report.
inline void correctEvent(std::span<uint8_t> event) {
  constexpr uint8_t kCommandComplete = 0x0e, kLowEnergy = 0x3e;
  constexpr uint8_t kReadLowEnergyFeatures[] = {0x03, 0x20};
  constexpr size_t kFeatures = 6;
  constexpr uint8_t kCodedPhy = 1 << 3; // bit 11 of the features
  constexpr uint8_t kExtendedReport = 0x0d;
  constexpr uint8_t kPhyMask = 0x1f;

  if (event.size() < 4) {
    return;
  }
  if ((event[0] == kCommandComplete) && (event.size() >= kFeatures + 2) &&
      std::equal(std::begin(kReadLowEnergyFeatures), std::end(kReadLowEnergyFeatures),
                 event.begin() + 3)) {
    event[kFeatures + 1] &= static_cast<uint8_t>(~kCodedPhy);
  } else if ((event[0] == kLowEnergy) && (event[2] == kExtendedReport)) {
    // Of each report: its two PHYs, and the length of the data after what every report has.
    constexpr size_t kPhys = 9, kDataLength = 23, kReport = 24;
    auto left = event.subspan(4);
    for (unsigned count = event[3]; count && (left.size() >= kReport); --count) {
      left[kPhys] &= kPhyMask;
      left[kPhys + 1] &= kPhyMask;
      left = left.subspan(std::min<size_t>(kReport + left[kDataLength], left.size()));
    }
  }
}
} // namespace desktop::bluetooth::broadcom
