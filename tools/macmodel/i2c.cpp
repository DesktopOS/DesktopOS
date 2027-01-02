/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: an I2C controller
 *   Desktop Tools
 **********************************************************/
#include "i2c.h"

#include "input.h"
#include "monitor.h"

namespace desktop::macmodel {
namespace {
constexpr uint32_t kStart = 1u << 8;
constexpr uint32_t kStop = 1u << 9;
constexpr uint32_t kRead = 1u << 10;
constexpr uint32_t kRefused = 1u << 21;
constexpr uint32_t kDone = 1u << 27;
} // namespace

void I2c::send(uint32_t value) {
  for (auto pin = firstPin_; pin <= firstPin_ + 1; ++pin) {
    if (functionOf(pin) != 1) {
      fail("I2C data sent without the controller's pin", pin);
    }
  }
  constexpr uint32_t kDivider = 0xff;
  constexpr uint32_t kFastest = 400000;
  if (!(control_ & kDivider) || (24000000 / 16 / (control_ & kDivider) > kFastest)) {
    fail("I2C data sent faster than the device takes it, with control", control_);
  }

  if (value & kStart) {
    which_ = (value >> 1) & 0x7f;
    addressed_ = (which_ >= device_) && (which_ < device_ + count_);
    reading_ = value & 1;
    if (!addressed_) {
      status_ |= kRefused;
    } else if (!reading_) {
      writtenCount_ = 0;
    }
  } else if (value & kRead) {
    auto wanted = value & 0xff;
    if (!addressed_ || !reading_ || (wanted > kFifo)) {
      fail("an I2C read that was not begun, of", wanted);
    }
    uint8_t bytes[kFifo];
    give_(which_, written_, writtenCount_, bytes, wanted);
    for (uint32_t i = 0; i < wanted; ++i) {
      received_[(first_ + receivedCount_++) % kFifo] = bytes[i];
    }
  } else if (addressed_) {
    if (reading_ || (writtenCount_ == kFifo)) {
      fail("an I2C write with nowhere to go,", value);
    }
    written_[writtenCount_++] = static_cast<uint8_t>(value);
  }

  if (value & kStop) {
    if (addressed_ && !reading_) {
      take_(which_, written_, writtenCount_);
    }
    status_ |= kDone;
    addressed_ = false;
  }
}

uint32_t I2c::read(uint64_t offset) {
  constexpr uint32_t kEmpty = 1u << 8;
  switch (offset) {
  case 0x04: {
    if (!receivedCount_) {
      return kEmpty;
    }
    auto value = received_[first_];
    first_ = (first_ + 1) % kFifo;
    --receivedCount_;
    return value;
  }
  case 0x14:
    return status_;
  case 0x18:
    return interrupts_;
  case 0x1c:
    return control_;
  case 0x28:
    return 7;
  default:
    fail("a read of an I2C register that is not modeled,", offset);
  }
}

void I2c::write(uint64_t offset, uint32_t value) {
  constexpr uint32_t kClearReceived = 1u << 10;
  constexpr uint32_t kEnabled = 1u << 11;
  switch (offset) {
  case 0x00:
    if (!(control_ & kEnabled)) {
      fail("I2C data sent by a controller that is not enabled,", value);
    }
    send(value);
    break;
  case 0x14:
    status_ &= ~value;
    break;
  case 0x18:
    interrupts_ = value;
    break;
  case 0x1c:
    control_ = value;
    if (value & kClearReceived) {
      receivedCount_ = 0;
    }
    break;
  default:
    fail("a write to an I2C register that is not modeled,", offset);
  }
  setLine(line_, status_ & interrupts_);
}
} // namespace desktop::macmodel
