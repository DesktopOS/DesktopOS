/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The registers of a Mac's USB-C port controller
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The CD321x that runs each USB-C port of a Mac, one of Texas Instruments' TPS6598x made for Apple.
// It settles the connection with the other end, and the power either gives, by itself: this only
// reads what it settled. Kept apart from the driver so it can be tested on the build machine.
//
// The chip takes commands through registers of its own, among them ones that change who gives power
// and how much. There is none here, and encodeWrite refuses every register but the two of the
// chip's interrupts.
namespace desktop::apple_typec {
enum class Register : uint8_t {
  kInterruptEvents = 0x14,
  kInterruptMask = 0x16,
  kInterruptClear = 0x18,
  kStatus = 0x1a,
  kDataStatus = 0x5f,
};

// The chip's interrupts this asks for: a plug in or out, and a change of what it carries.
constexpr uint64_t kPlugEvent = uint64_t{1} << 1;
constexpr uint64_t kStatusChanged = uint64_t{1} << 8;
constexpr uint64_t kDataStatusChanged = uint64_t{1} << 10;
constexpr uint64_t kWanted = kPlugEvent | kStatusChanged | kDataStatusChanged;

// A register on the bus is its length and then its bytes, the least significant first.
constexpr size_t kLongest = sizeof(uint64_t);

// What to send to write a register, or nothing for one that is not to be written.
inline std::optional<std::vector<uint8_t>> encodeWrite(Register which, uint64_t value) {
  if ((which != Register::kInterruptMask) && (which != Register::kInterruptClear)) {
    return std::nullopt;
  }
  std::vector<uint8_t> bytes = {static_cast<uint8_t>(which), kLongest};
  for (size_t i = 0; i < kLongest; ++i) {
    bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
  }
  return bytes;
}

// The value of a register that was asked for with its length before it. Nothing if it is shorter
// than what was asked for.
inline std::optional<uint64_t> decodeRead(std::span<const uint8_t> bytes) {
  if (bytes.empty() || (bytes.size() - 1 > kLongest) || (bytes[0] < bytes.size() - 1)) {
    return std::nullopt;
  }
  uint64_t value = 0;
  for (size_t i = 1; i < bytes.size(); ++i) {
    value |= uint64_t{bytes[i]} << (8 * (i - 1));
  }
  return value;
}

// What is in the port. Drivers see it as UsbcState (drivers/usbc.capnp).
struct State {
  bool plugged = false;
  bool flipped = false;
  bool usb2 = false;
  bool usb3 = false;
  bool displayPort = false;
  bool thunderbolt = false;
  bool host = false;

  bool operator==(const State &) const = default;
};

inline State stateOf(uint64_t status, uint64_t data) {
  constexpr uint64_t kPlugged = 1u << 0;
  constexpr uint64_t kUpsideDown = 1u << 4;
  constexpr uint64_t kConnected = 1u << 0;
  constexpr uint64_t kUsb2 = 1u << 4;
  constexpr uint64_t kUsb3 = 1u << 5;
  constexpr uint64_t kIsDevice = 1u << 7;
  constexpr uint64_t kDisplayPort = 1u << 8;
  constexpr uint64_t kThunderbolt = 1u << 16;

  State state;
  if (!(status & kPlugged)) {
    return state;
  }
  state.plugged = true;
  state.flipped = status & kUpsideDown;
  if (!(data & kConnected)) {
    return state;
  }
  state.usb2 = data & kUsb2;
  state.usb3 = data & kUsb3;
  state.displayPort = data & kDisplayPort;
  state.thunderbolt = data & kThunderbolt;
  state.host = (state.usb2 || state.usb3) && !(data & kIsDevice);
  return state;
}
} // namespace desktop::apple_typec
