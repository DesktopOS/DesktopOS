/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's power chip is told
 *   Desktop Devicetree Service
 **********************************************************/
#include "powerchip.h"

#include <chrono>
#include <optional>

namespace desktop::devicetree {
namespace {
// The chip's place on its bus and the values in it there are to use: where each is, and the largest
// it is set to, or nothing for one that is only read. In order, they are the stage the last start
// reached, which is zero once the machine stops in order; how many starts failed; how many
// panicked; whether the machine is to stay off; and what to add to the SMC's clock for the time.
struct Allowed {
  uint16_t address;
  uint8_t shift;
  uint8_t bits;
  std::optional<uint8_t> largest;
};
constexpr uint8_t kChip = 0xf;
constexpr Allowed kAllowed[] = {
    {0x6001, 0, 8, 0},
    {0x6002, 0, 4, 0},
    {0x6002, 4, 4, 0},
    {0x600f, 3, 1, 1},
    {0x1411, 0, 48, std::nullopt},
};

const Allowed *allowedFor(const ChipValue &which) {
  for (const auto &each : kAllowed) {
    if ((which.chip == kChip) && (each.address == which.address) && (each.shift == which.shift) &&
        (each.bits == which.bits)) {
      return &each;
    }
  }
  return nullptr;
}

// Of a value in one byte, which every one that is written is.
uint8_t maskOf(const ChipValue &which) {
  return static_cast<uint8_t>(((1u << which.bits) - 1) << which.shift);
}

// The controller's registers. A command is written to one and its answer read from another, a word
// at a time, and the first says whether either has any left.
constexpr uint32_t kStatus = 0x00;
constexpr uint32_t kNothingToSend = 1u << 8;
constexpr uint32_t kNothingToRead = 1u << 24;
constexpr uint32_t kCommand = 0x04;
constexpr uint32_t kAnswer = 0x08;

// A command: the operation, which chip it is for, a bit that ends it, and the address in the chip.
// The two operations here take an address of 16 bits and move one byte. The answer repeats the
// first two, with a bit for a write that was taken and one for each byte read that arrived whole.
constexpr uint32_t kWriteByte = 0x30;
constexpr uint32_t kReadByte = 0x38;
constexpr unsigned kChipShift = 8;
constexpr uint32_t kEnd = 1u << 15;
constexpr unsigned kAddressShift = 16;
constexpr uint32_t kAnswered = 0x7fff;
constexpr uint32_t kTaken = 1u << 15;
constexpr uint32_t kArrived = 1u << 16;

// How long the chip is given to answer, which takes it some microseconds.
constexpr std::chrono::milliseconds kPatience{10};

// More words than an answer has, so that a controller that always has another is given up on.
constexpr unsigned kMostWords = 64;

SystemCallError answer(ChipBus &bus, uint32_t &word) {
  auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (bus.read(kStatus) & kNothingToRead) {
    if (std::chrono::steady_clock::now() > deadline) {
      return SystemCallError::kTimedOut;
    }
  }
  word = bus.read(kAnswer);
  return SystemCallError::kSuccess;
}

// Sends one command, if none is on its way and no answer is left from an earlier one, and checks
// that what comes back is its answer.
SystemCallError send(ChipBus &bus, uint32_t operation, const ChipValue &which, const uint8_t *value,
                     uint32_t expected) {
  if (!(bus.read(kStatus) & kNothingToSend)) {
    return SystemCallError::kUnexpected;
  }
  for (unsigned words = 0; !(bus.read(kStatus) & kNothingToRead); ++words) {
    if (words == kMostWords) {
      return SystemCallError::kUnexpected;
    }
    (void)bus.read(kAnswer);
  }

  auto command = operation | (uint32_t{which.chip} << kChipShift);
  bus.write(kCommand, command | kEnd | (uint32_t{which.address} << kAddressShift));
  if (value) {
    bus.write(kCommand, *value);
  }
  uint32_t word = 0;
  auto status = answer(bus, word);
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  return (((word & kAnswered) == command) && (word & expected)) ? SystemCallError::kSuccess
                                                                : SystemCallError::kUnexpected;
}

SystemCallError readByte(ChipBus &bus, const ChipValue &which, uint8_t &byte) {
  auto status = send(bus, kReadByte, which, nullptr, kArrived);
  uint32_t word = 0;
  if (status == SystemCallError::kSuccess) {
    status = answer(bus, word);
  }
  byte = static_cast<uint8_t>(word);
  return status;
}
} // namespace

SystemCallError readChip(ChipBus &bus, const ChipValue &which, uint64_t &value) {
  if (!allowedFor(which)) {
    return SystemCallError::kAccessDenied;
  }
  value = 0;
  auto at = which;
  for (unsigned shift = 0; shift < which.bits; shift += 8, ++at.address) {
    uint8_t byte = 0;
    auto status = readByte(bus, at, byte);
    if (status != SystemCallError::kSuccess) {
      return status;
    }
    value |= uint64_t{byte} << shift;
  }
  if (which.bits < 8) {
    value = (value & maskOf(which)) >> which.shift;
  }
  return SystemCallError::kSuccess;
}

SystemCallError writeChip(ChipBus &bus, const ChipValue &which, uint8_t value) {
  auto allowed = allowedFor(which);
  if (!allowed || !allowed->largest || (value > *allowed->largest)) {
    return SystemCallError::kAccessDenied;
  }

  uint8_t before = 0;
  auto status = readByte(bus, which, before);
  auto wanted = static_cast<uint8_t>((before & ~maskOf(which)) | (value << which.shift));
  if ((status != SystemCallError::kSuccess) || (wanted == before)) {
    return status;
  }
  status = send(bus, kWriteByte, which, &wanted, kTaken);
  if (status != SystemCallError::kSuccess) {
    return status;
  }

  uint64_t after = 0;
  status = readChip(bus, which, after);
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  return (after == value) ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}
} // namespace desktop::devicetree
