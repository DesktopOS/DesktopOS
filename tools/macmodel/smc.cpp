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

constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

// It answers before it turns the machine off, this many thousandths of a second later.
constexpr uint64_t kDelay = 20;
uint64_t TurnsOffAt;

bool Warned;
void hear(uint64_t message);
constinit Coprocessor Processor(kMailboxLine, nullptr, hear);

// The machine's state is the one key there is to write. A Mac told to turn off restarts unless its
// power chip has been told that it stays off.
void hear(uint64_t message) {
  auto command = message & 0xff;
  auto identifier = message & 0xf000;
  auto size = (message >> 16) & 0xffff;
  auto key = static_cast<uint32_t>(message >> 32);
  if (command == 0x17) {
    Processor.say(kValues);
    return;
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

void initializeSmc() { Processor.leaveAsleep(); }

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
