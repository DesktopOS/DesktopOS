/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: coprocessors
 *   Desktop Tools
 **********************************************************/
#include "coprocessor.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
constexpr uint64_t kPage = 0x1000;

// The endpoints every coprocessor has, and those that ask for memory: a crash report, a system log,
// reports and another log.
constexpr uint32_t kEndpoints = 0x11f;
constexpr uint32_t kGiven = (1u << 1) | (1u << 2) | (1u << 4) | (1u << 8);
constexpr uint64_t kPages = 4;
constexpr uint64_t kLogSize = 0x5000;

// The coprocessor's own memory, where it has any, as an address that is only a number here.
constexpr uint64_t kOwnMemory = 0x291e00000;

constexpr uint64_t kLast = uint64_t{1} << 51;
constexpr uint64_t kSecondGroup = uint64_t{1} << 32;

constexpr uint64_t management(uint64_t kind, uint64_t rest) { return (kind << 52) | rest; }
} // namespace

void Coprocessor::say(uint64_t endpoint, uint64_t data) {
  if (count_ == kMost) {
    fail("a coprocessor's mailbox left unread, with messages in it:", count_);
  }
  mails_[(first_ + count_++) % kMost] = {data, endpoint};
  setLine(line_, true);
}

void Coprocessor::sayHello() {
  step_ = kHello;
  started_ = given_ = 0;
  opened_ = 0;
  say(0, management(1, (12 << 16) | 11));
}

// An entry in the system log, which waits to be answered.
void Coprocessor::writeEntry() {
  constexpr uint64_t kText = 64;
  constexpr uint32_t kIndex = 1;
  constexpr char kSource[] = "model";
  constexpr char kLine[] = "The coprocessor is up.\n";
  say(2, management(8, (kText << 24) | 8));
  auto *entry = shared_(log_ + kIndex * (32 + kText), 32 + kText);
  copy(entry + 8, kSource, sizeof(kSource));
  copy(entry + 32, kLine, sizeof(kLine));
  say(2, management(5, kIndex));
  step_ = kEntry;
}

void Coprocessor::wake() {
  step_ = kAwake;
  if (wanted_) {
    say(0, management(7, 0x20));
    wanted_ = false;
  }
}

void Coprocessor::hearManagement(uint64_t data) {
  auto rest = data & 0xfffffffffffff;
  switch ((data >> 52) & 0xff) {
  case 2:
    if ((step_ != kHello) || ((data & 0xffffffff) != ((12 << 16) | 12))) {
      break;
    }
    step_ = kFirstEndpoints;
    say(0, management(8, kEndpoints));
    return;
  case 8:
    if ((step_ == kFirstEndpoints) && (rest == 1)) {
      step_ = kLastEndpoints;
      say(0, management(8, kLast | kSecondGroup | own_));
      return;
    }
    if ((step_ == kLastEndpoints) && (rest == (kLast | kSecondGroup))) {
      step_ = kMemory;
      return;
    }
    break;
  case 5: {
    auto endpoint = (data >> 32) & 0xff;
    if ((endpoint > 31) && (endpoint < 64) && (own_ & (1u << (endpoint - 32))) &&
        (step_ == kAwake) && joined_ && (data & 2) &&
        ((endpoint == endpoint_) ? hear_ != nullptr : hearMore_ != nullptr)) {
      opened_ |= 1u << (endpoint - 32);
      return;
    }
    if ((step_ != kMemory) || !(data & 2) || (endpoint > 31) || !(kEndpoints & (1u << endpoint)) ||
        (started_ & (1u << endpoint))) {
      break;
    }
    started_ |= 1u << endpoint;
    if (!(kGiven & (1u << endpoint))) {
      return;
    }
    if (endpoint == 8) {
      say(8, (uint64_t{1} << 56) | (kLogSize << 36) | (shared_ ? 0 : kOwnMemory / kPage));
    } else {
      say(endpoint, management(1, (kPages << 44) | (shared_ ? 0 : kOwnMemory)));
    }
    if (!shared_) {
      given_ |= 1u << endpoint;
      if (given_ == kGiven) {
        wake();
      }
    }
    return;
  }
  case 6:
    if ((data & 0xffff) == 0x220) {
      if (step_ == kAsleep) {
        sayHello();
      }
      wanted_ = true;
      if (step_ == kAwake) {
        wake();
      }
      return;
    }
    if (((data & 0xffff) == 1) && (step_ == kAwake) && !joined_) {
      step_ = kAsleep;
      say(0, management(7, 1));
      return;
    }
    break;
  case 11:
    if ((step_ == kAwake) && (((data & 0xffff) == 0x20) || ((data & 0xffff) == 0x10))) {
      joined_ = (data & 0xffff) == 0x20;
      say(0, management(11, data & 0xffff));
      return;
    }
    break;
  default:
    break;
  }
  fail("a coprocessor told what it does not expect,", data);
}

void Coprocessor::hearMemory(uint32_t endpoint, uint64_t data) {
  auto address = data & 0xfffffffffff;
  auto size = ((data >> 44) & 0xff) * kPage;
  auto right = (((data >> 52) & 0xff) == 1) && (size == kPages * kPage);
  if (endpoint == 8) {
    address = (data & 0xfffffffff) * kPage;
    size = (data >> 36) & 0xfffff;
    right = ((data >> 56) == 1) && (size == kLogSize);
  }
  if (!right) {
    fail("a coprocessor given other memory than it asked for,", data);
  }

  auto *memory = shared_(address, size);
  for (uint64_t at = 0; at < size; ++at) {
    if (memory[at]) {
      fail("a coprocessor given memory that is not cleared, at", address + at);
    }
  }
  if (endpoint == 2) {
    log_ = address;
  }
  given_ |= 1u << endpoint;
  if (given_ == kGiven) {
    writeEntry();
  }
}

void Coprocessor::hear(uint64_t data, uint64_t endpoint) {
  if (!running_) {
    fail("a message to a coprocessor that is stopped,", data);
  }
  if (!endpoint) {
    hearManagement(data);
  } else if ((endpoint > 31) && (endpoint < 64) && (opened_ & (1u << (endpoint - 32))) && awake()) {
    (endpoint == endpoint_) ? hear_(data) : hearMore_(static_cast<uint32_t>(endpoint), data);
  } else if ((endpoint == 2) && (step_ == kEntry) && (((data >> 52) & 0xff) == 5)) {
    wake();
  } else if (shared_ && (endpoint < 32) && (step_ == kMemory) &&
             (kGiven & started_ & ~given_ & (1u << endpoint))) {
    hearMemory(static_cast<uint32_t>(endpoint), data);
  } else {
    fail("a message to an endpoint of a coprocessor's that expects none,", endpoint);
  }
}

uint64_t Coprocessor::readMailbox(uint64_t offset) {
  if (((offset == 0x830) || (offset == 0x838)) && !count_) {
    fail("a message read from a mailbox that has none, at", offset);
  }
  switch (offset) {
  case 0x110:
    return 1u << 17;
  case 0x114:
    return count_ ? 0 : (1u << 17);
  case 0x830:
    return mails_[first_].data;
  case 0x838: {
    auto endpoint = mails_[first_].endpoint;
    first_ = (first_ + 1) % kMost;
    --count_;
    setLine(line_, count_);
    return endpoint;
  }
  default:
    fail("a read of a mailbox's register that is not modeled,", offset);
  }
}

void Coprocessor::writeMailbox(uint64_t offset, uint64_t value) {
  switch (offset) {
  case 0x800:
    sent_ = value;
    break;
  case 0x808:
    hear(sent_, value);
    break;
  default:
    fail("a write to a mailbox's register that is not modeled,", offset);
  }
}

// Stopped any way but asleep, it does not come back.
void Coprocessor::run(bool run) {
  if (run && !running_) {
    if (step_ != kStopped) {
      fail("a coprocessor started without a reset, from step", step_);
    }
    running_ = true;
    sayHello();
  } else if (!run && running_) {
    if (step_ != kAsleep) {
      fail("a coprocessor stopped before it slept, at step", step_);
    }
    running_ = false;
  }
}

void Coprocessor::reset() {
  if (running_) {
    fail("a coprocessor reset while it runs, at step", step_);
  }
  step_ = kStopped;
  wanted_ = joined_ = false;
  first_ = count_ = 0;
  setLine(line_, false);
}

void Coprocessor::leaveAsleep() {
  running_ = true;
  step_ = kAsleep;
}
} // namespace desktop::macmodel
