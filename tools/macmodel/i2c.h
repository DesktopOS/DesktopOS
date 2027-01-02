/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: an I2C controller
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// One of the Mac's I2C controllers and the devices on it. What the controller is sent is a byte
// with the start and stop around it, or how many bytes to read. A byte takes no time here. What is
// on one takes its lock around every call.
namespace desktop::macmodel {
class I2c {
public:
  // Raises `line`, and is wired to pin `firstPin` of the larger pin controller and the one after.
  // `count` devices answer to the addresses from `device` on, and both calls say which of them it
  // is. `take` is given each write once it ends, and `give` puts `wanted` bytes of what is read at
  // `into`, after the last write, which did not have to end.
  constexpr I2c(uint32_t line, uint32_t firstPin, uint8_t device, uint8_t count,
                void (*take)(uint8_t device, const uint8_t *bytes, uint32_t length),
                void (*give)(uint8_t device, const uint8_t *written, uint32_t length, uint8_t *into,
                             uint32_t wanted))
      : line_(line), firstPin_(firstPin), device_(device), count_(count), take_(take), give_(give) {
  }

  // Its registers.
  uint32_t read(uint64_t offset);
  void write(uint64_t offset, uint32_t value);

private:
  static constexpr uint32_t kFifo = 80;

  void send(uint32_t value);

  uint32_t line_;
  uint32_t firstPin_;
  uint8_t device_;
  uint8_t count_;
  void (*take_)(uint8_t, const uint8_t *, uint32_t);
  void (*give_)(uint8_t, const uint8_t *, uint32_t, uint8_t *, uint32_t);
  uint32_t status_ = 0;
  uint32_t interrupts_ = 0;
  uint32_t control_ = 0;

  // The transfer under way: whether a device answered to its address and which, what was written to
  // it, and what was read and not yet taken.
  bool addressed_ = false;
  uint8_t which_ = 0;
  bool reading_ = false;
  uint8_t written_[kFifo] = {};
  uint32_t writtenCount_ = 0;
  uint8_t received_[kFifo] = {};
  uint32_t first_ = 0;
  uint32_t receivedCount_ = 0;
};
} // namespace desktop::macmodel
