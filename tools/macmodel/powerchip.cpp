/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the power chip
 *   Desktop Tools
 **********************************************************/
#include "powerchip.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
Lock PowerChipLock;

constexpr uint64_t kBus = 0x2920a1300;
constexpr uint64_t kBusSize = 0x100;

// The bytes there are, as a Mac may leave them: the stage its boot loader got to, one failed start
// and two panics, the bit that has the machine stay off, clear among others that are set, and the
// six to add to the SMC's clock for the time, which are only read.
constexpr uint32_t kStageAddress = 0x6001;
constexpr uint32_t kCountsAddress = 0x6002;
constexpr uint32_t kFlagsAddress = 0x600f;
constexpr uint32_t kClockAddress = 0x1411;
constexpr uint32_t kClockBytes = 6;
constexpr uint8_t kStayOff = 1 << 3;
uint8_t Stage = 0x2f;
uint8_t Counts = 0x21;
uint8_t Flags = 0xa5;
uint8_t ClockOffset[kClockBytes];

// What is left to read of the answer to a command, and a write whose byte is still to come.
constexpr uint32_t kMost = 2;
uint32_t Words[kMost];
uint32_t First;
uint32_t Count;
uint32_t Writing;

// A command to the one chip there is: its operation, the chip and the bit that ends it.
constexpr uint32_t kWriteByte = 0x8f30;
constexpr uint32_t kReadByte = 0x8f38;

uint8_t *byteAt(uint32_t address) {
  if ((address >= kClockAddress) && (address < kClockAddress + kClockBytes)) {
    return &ClockOffset[address - kClockAddress];
  }
  switch (address) {
  case kStageAddress:
    return &Stage;
  case kCountsAddress:
    return &Counts;
  case kFlagsAddress:
    return &Flags;
  default:
    fail("the power chip used at", address);
  }
}

void answer(uint32_t word) { Words[Count++] = word; }

void command(uint32_t word) {
  if (Count) {
    fail("the power chip told something before its answer was read,", word);
  }
  First = 0;
  if (Writing) {
    auto address = Writing >> 16;
    auto &byte = *byteAt(address);
    auto allowed = (address == kFlagsAddress)    ? !((word ^ byte) & ~uint32_t{kStayOff})
                   : (address == kCountsAddress) ? !(word & ~uint32_t{byte})
                                                 : !word;
    if (!allowed) {
      fail("the power chip set to what it is not to be, at", address << 8 | (word & 0xff));
    }
    byte = static_cast<uint8_t>(word);
    Writing = 0;
    answer((kWriteByte & 0x7fff) | (1u << 15));
    return;
  }

  auto &byte = *byteAt(word >> 16);
  if ((word & 0xffff) == kWriteByte) {
    if ((word >> 16) < kStageAddress) {
      fail("the power chip told to change what it only gives, at", word >> 16);
    }
    Writing = word;
  } else if ((word & 0xffff) == kReadByte) {
    answer((kReadByte & 0x7fff) | (1u << 16));
    answer(byte);
  } else {
    fail("the power chip given an unknown command,", word);
  }
}
} // namespace

bool isPowerChip(uint64_t address) { return (address >= kBus) && (address < kBus + kBusSize); }

uint32_t readPowerChip(uint64_t address) {
  Region region(PowerChipLock);
  switch (address - kBus) {
  case 0x00:
    return (1u << 8) | (Count ? 0 : 1u << 24);
  case 0x08: {
    if (!Count) {
      fail("an answer read that the power chip did not give, at", address);
    }
    --Count;
    return Words[First++];
  }
  default:
    fail("a read of an unknown register of the power chip's bus, at", address);
  }
}

void writePowerChip(uint64_t address, uint32_t value) {
  Region region(PowerChipLock);
  if (address != kBus + 0x04) {
    fail("a write to an unknown register of the power chip's bus, at", address);
  }
  command(value);
}

void setClockOffset(uint64_t offset) {
  for (auto &byte : ClockOffset) {
    byte = static_cast<uint8_t>(offset);
    offset >>= 8;
  }
}

bool staysOff() {
  Region region(PowerChipLock);
  if (Stage) {
    fail("the machine turned off with its boot stage still at", Stage);
  }
  if (Counts) {
    fail("the machine turned off with failed starts still counted,", Counts);
  }
  return Flags & kStayOff;
}
} // namespace desktop::macmodel
