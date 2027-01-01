/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the SMC
 *   Desktop Tools
 **********************************************************/
#include "smc.h"

#include "coprocessor.h"
#include "monitor.h"
#include "powerchip.h"

namespace desktop::macmodel {
namespace {
// One processor at a time. Taken before the interrupt controller's.
Lock SmcLock;

constexpr uint64_t kMailbox = 0x290408000;
constexpr uint64_t kMailboxSize = 0x4000;
constexpr uint32_t kMailboxLine = 0x2f5;

// Where in the coprocessor's memory a key's value goes, which it is asked for.
constexpr uint64_t kValues = 0x291ef8000;
constexpr uint32_t kValueWords = 16;
uint32_t Values[kValueWords];

constexpr uint8_t kNoSuchKey = 0x84;

// What makes a pin an output that is on.
constexpr uint32_t kPinOn = 0x01000001;
uint64_t WirelessPoweredSince;

constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

// The pins that turn on the HDMI port and what converts for it.
struct Switch {
  uint32_t name;
  uint32_t on;
};
Switch HdmiSwitches[] = {{letters("gP17"), 0}, {letters("gP06"), 0}};

// The keys there are to read, with the charger in use, a battery it charges and the lid open. A
// number's least significant byte is its first, but for the charge left, which is as the battery's
// gauge gives it.
struct Key {
  uint32_t name;
  uint32_t type;
  uint32_t size;
  uint32_t value;
};
constexpr uint32_t flt(float value) { return __builtin_bit_cast(uint32_t, value); }
Key Keys[] = {
    {letters("BUIC"), letters("ui8 "), 1, 62},
    {letters("B0RM"), letters("ui16"), 2, __builtin_bswap16(5146)},
    {letters("B0FC"), letters("ui16"), 2, 8300},
    {letters("B0DC"), letters("ui16"), 2, 8694},
    {letters("B0AV"), letters("ui16"), 2, 12100},
    {letters("B0AC"), letters("si16"), 2, 3000},
    {letters("B0CT"), letters("ui16"), 2, 123},
    {letters("B0TE"), letters("ui16"), 2, 0xffff},
    {letters("B0TF"), letters("ui16"), 2, 80},
    {letters("BCF0"), letters("ui32"), 4, 0},
    {letters("CHIS"), letters("ui32"), 4, 1},
    {letters("MSLD"), letters("ui8 "), 1, 0},
    {letters("PSTR"), letters("flt "), 4, flt(11.5f)},
    {letters("TB0T"), letters("flt "), 4, flt(30.25f)},
    {letters("TW0P"), letters("flt "), 4, flt(34.0f)},
    {letters("F0Ac"), letters("flt "), 4, flt(1500.0f)},
    {letters("F0Mx"), letters("flt "), 4, flt(5777.0f)},
};

Key *keyOf(uint32_t name) {
  for (auto &key : Keys) {
    if (key.name == name) {
      return &key;
    }
  }
  return nullptr;
}

// Its clock, whose value is longer than an answer has room for: 32768ths of a second since the
// board was turned on, and a day.
constexpr uint32_t kClock = letters("CLKM");
constexpr uint32_t kClockSize = 6;
constexpr uint64_t kClockStart = uint64_t{24 * 60 * 60} << 15;
uint64_t clock() {
  return kClockStart + READ_REGISTER("cntpct_el0") / (READ_REGISTER("cntfrq_el0") >> 15);
}

// Whether it says when something happens, which it does once it has been told to.
bool Notices;

// It answers before it turns the machine off, this many thousandths of a second later.
constexpr uint64_t kDelay = 20;
uint64_t TurnsOffAt;

bool Warned;
void hear(uint64_t message);
constinit Coprocessor Processor(kMailboxLine, nullptr, hear);

// What a key's value is like: its size, then the four letters of its type.
void describe(uint32_t type, uint32_t size) {
  auto letters = __builtin_bswap32(type);
  Values[0] = size | (letters << 8);
  Values[1] = letters >> 24;
}

// Reads a key, or says what it is like.
void tell(uint64_t identifier, bool read, uint32_t name, uint64_t size) {
  auto *key = keyOf(name);
  if (!key && (name != kClock)) {
    Processor.say(identifier | kNoSuchKey);
    return;
  }
  auto own = key ? key->size : kClockSize;
  if (!read) {
    describe(key ? key->type : letters("hex_"), own);
    Processor.say(identifier);
    return;
  }
  if (size != own) {
    fail("a key read in another size than its own,", name);
  }
  if (key) {
    Processor.say(identifier | (size << 16) | (uint64_t{key->value} << 32));
    return;
  }
  auto now = clock();
  Values[0] = static_cast<uint32_t>(now);
  Values[1] = static_cast<uint32_t>(now >> 32) & 0xffff;
  Processor.say(identifier | (size << 16));
}

// The keys there are to write are the machine's state, whether to say what happens, and the pins
// that turn on the wireless card, the HDMI port and its converter, which are not to be turned off
// again. A Mac told to turn off
// restarts unless its power chip has been told that it stays off.
void hear(uint64_t message) {
  auto command = message & 0xff;
  auto identifier = message & 0xf000;
  auto size = (message >> 16) & 0xffff;
  auto key = static_cast<uint32_t>(message >> 32);
  if (command == 0x17) {
    Processor.say(kValues);
    return;
  }
  if ((command == 0x10) || (command == 0x13)) {
    tell(identifier, command == 0x10, key, size);
    return;
  }
  if ((command == 0x11) && (key == letters("NTAP")) && (size == 1) && ((Values[0] & 0xff) == 1)) {
    Notices = true;
    Processor.say(identifier);
    return;
  }
  if ((command == 0x11) && (key == letters("gP0d")) && (size == 4) && (Values[0] == kPinOn)) {
    if (!__atomic_load_n(&WirelessPoweredSince, __ATOMIC_RELAXED)) {
      __atomic_store_n(&WirelessPoweredSince, nanoseconds(), __ATOMIC_RELEASE);
    }
    Processor.say(identifier);
    return;
  }
  for (auto &each : HdmiSwitches) {
    if ((command == 0x11) && (key == each.name) && (size == 4) && (Values[0] == kPinOn)) {
      __atomic_store_n(&each.on, 1u, __ATOMIC_RELEASE);
      Processor.say(identifier);
      return;
    }
  }
  if ((command != 0x11) || (key != letters("MBSE")) || (size != 4)) {
    fail("the SMC asked for what it is not to be,", message);
  }
  if (Values[0] == letters("offw")) {
    Warned = true;
  } else if ((Values[0] == letters("off1")) && Warned) {
    __atomic_store_n(&TurnsOffAt,
                     READ_REGISTER("cntpct_el0") + READ_REGISTER("cntfrq_el0") * kDelay / 1000,
                     __ATOMIC_RELEASE);
  } else {
    fail("the SMC told of a state the machine is not to be in,", Values[0]);
  }
  Processor.say(identifier);
}

bool isMailbox(uint64_t address) {
  return (address >= kMailbox) && (address < kMailbox + kMailboxSize);
}
} // namespace

void initializeSmc(uint64_t seconds) {
  Processor.leaveAsleep();
  setClockOffset(((seconds << 15) - clock()) & 0xffffffffffff);
}

uint64_t wirelessPoweredSince() { return __atomic_load_n(&WirelessPoweredSince, __ATOMIC_ACQUIRE); }

bool convertsToHdmi() {
  return __atomic_load_n(&HdmiSwitches[0].on, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&HdmiSwitches[1].on, __ATOMIC_ACQUIRE);
}

void changeKey(uint32_t name, uint32_t value) {
  Region region(SmcLock);
  if (auto *key = keyOf(name)) {
    key->value = value;
  }
}

void notice(uint32_t what) {
  Region region(SmcLock);
  if (Notices && Processor.awake()) {
    Processor.say(0x18 | (uint64_t{what} << 32));
  }
}

void checkSmc() {
  auto at = __atomic_load_n(&TurnsOffAt, __ATOMIC_ACQUIRE);
  if (!at || (READ_REGISTER("cntpct_el0") < at) ||
      !__atomic_exchange_n(&TurnsOffAt, uint64_t{0}, __ATOMIC_ACQ_REL)) {
    return;
  }
  if (!staysOff()) {
    print("\nThe Mac model restarts, since its power chip was not told that it stays off.\n");
    reset();
  }
  print("\nThe Mac model's SMC was told to turn the machine off.\n");
  turnOff();
}

bool isSmc(uint64_t address) {
  return isMailbox(address) ||
         ((address >= kValues) && (address < kValues + kValueWords * sizeof(uint32_t)));
}

uint64_t readSmc(uint64_t address, bool wide) {
  Region region(SmcLock);
  checkMailWidth(address, kMailbox, wide);
  return isMailbox(address) ? Processor.readMailbox(address - kMailbox)
                            : Values[(address - kValues) / 4];
}

void writeSmc(uint64_t address, uint64_t value, bool wide) {
  Region region(SmcLock);
  checkMailWidth(address, kMailbox, wide);
  if (isMailbox(address)) {
    Processor.writeMailbox(address - kMailbox, value);
  } else {
    Values[(address - kValues) / 4] = static_cast<uint32_t>(value);
  }
}
} // namespace desktop::macmodel
