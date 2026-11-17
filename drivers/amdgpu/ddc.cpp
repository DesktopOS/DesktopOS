/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DDC lines through the I2C engine
 *   Desktop Drivers
 **********************************************************/
#include "ddc.h"

#include "dcn.h"

#include <chrono>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {
// The values amdgpu wrote for every transfer in the laptop's trace: a prescale of 240 reference
// clocks, which is 100 kHz, with the start and stop timing and threshold it uses; and the line
// enabled with a time limit of 3.
constexpr uint32_t kSpeed = 0x00f00202;
constexpr uint32_t kSetup = 0x03000040;

// Where the read's bytes start in the engine's buffer: after the first transaction's address and
// offset, and the second's address.
constexpr uint32_t kReadIndex = 3;

// How long to wait for the engine to be granted and for a transfer: the longest read is about
// 13 ms, and the setup's time limit stops a stuck one before this.
constexpr auto kGrantTimeout = std::chrono::milliseconds(2);
constexpr auto kTransferTimeout = std::chrono::milliseconds(50);
constexpr useconds_t kPoll = 200;
} // namespace

const char *DdcLine::describe(Result result) {
  switch (result) {
  case Result::kOk:
    return "done";
  case Result::kBusy:
    return "the I2C engine was not granted";
  case Result::kNack:
    return "nothing answered";
  case Result::kFailed:
    return "the transfer failed";
  case Result::kTimeout:
    return "the transfer did not finish";
  }
  return "?";
}

// The software request, at normal priority, granted once the engine reports software owns its
// registers. The display microcontroller is the other user, and this driver never loads it.
bool DdcLine::acquire() {
  mmio_.modify(kDcI2cArbitration, kI2cSwPriority | kI2cSwDone,
               kI2cSwPriorityNormal | kI2cSwUseRequest);
  auto deadline = std::chrono::steady_clock::now() + kGrantTimeout;
  while ((mmio_.read(kDcI2cArbitration) & kI2cRegRwStatus) != kI2cRegRwSoftware) {
    if (std::chrono::steady_clock::now() >= deadline) {
      release();
      return false;
    }
    usleep(kPoll / 4);
  }
  return true;
}

void DdcLine::release() { mmio_.modify(kDcI2cArbitration, kI2cSwUseRequest, kI2cSwDone); }

uint32_t DdcLine::select() const { return uint32_t{line_} << kI2cDdcSelectShift; }

// The pins to the engine, their GPIO masks cleared and out of AUX mode with the pad enables amdgpu
// left on, the engine taken and set up for the line. False if it was not granted.
bool DdcLine::begin() {
  mmio_.modify(at(kDcGpioDdcMask, line_, kDdcStride), kDdcClockMask | kDdcDataMask | kAuxPadMode,
               kDdcClockPadEnable | kDdcDataPadEnable);
  if (!acquire()) {
    return false;
  }
  mmio_.write(at(kDcI2cDdcSpeed, line_, kI2cLineStride), kSpeed);
  mmio_.write(kDcI2cControl, select() | kI2cSwStatusReset);
  mmio_.write(at(kDcI2cDdcSetup, line_, kI2cLineStride), kSetup);
  return true;
}

// Runs the `transactions` queued, polling until they are done, fail or take too long.
DdcLine::Result DdcLine::run(unsigned transactions) {
  auto queued = select() | ((transactions - 1) << kI2cTransactionCountShift);
  mmio_.write(kDcI2cControl, queued);
  mmio_.write(kDcI2cControl, queued | kI2cGo);
  auto deadline = std::chrono::steady_clock::now() + kTransferTimeout;
  for (;;) {
    auto status = mmio_.read(kDcI2cSwStatus);
    if (status & kI2cFailed) {
      return (status & kI2cStoppedOnNack) ? Result::kNack : Result::kFailed;
    }
    if (status & kI2cDone) {
      return Result::kOk;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return Result::kTimeout;
    }
    usleep(kPoll);
  }
}

void DdcLine::end() {
  mmio_.write(kDcI2cControl, select() | kI2cSwStatusReset);
  release();
}

DdcLine::Result DdcLine::read(uint8_t address, uint8_t offset, std::span<uint8_t> into) {
  if (into.empty() || (into.size() > kMaxRead)) {
    return Result::kFailed;
  }
  if (!begin()) {
    return Result::kBusy;
  }

  // The offset written, then the bytes read after a repeated start; either stops on a NACK.
  mmio_.write(kDcI2cTransaction0, kI2cStart | kI2cStopOnNack | (1u << kI2cCountShift));
  mmio_.write(kDcI2cData, kI2cIndexWrite | (uint32_t{address} << 1) << kI2cDataShift);
  mmio_.write(kDcI2cData, uint32_t{offset} << kI2cDataShift);
  mmio_.write(kDcI2cTransaction1, kI2cStart | kI2cStop | kI2cStopOnNack | kI2cRead |
                                      (static_cast<uint32_t>(into.size()) << kI2cCountShift));
  mmio_.write(kDcI2cData, ((uint32_t{address} << 1) | 1) << kI2cDataShift);

  auto result = run(2);
  if (result == Result::kOk) {
    mmio_.write(kDcI2cData, kI2cIndexWrite | (kReadIndex << kI2cIndexShift) | kI2cDataRead);
    for (auto &byte : into) {
      byte = static_cast<uint8_t>(mmio_.read(kDcI2cData) >> kI2cDataShift);
    }
  }
  end();
  return result;
}

DdcLine::Result DdcLine::write(uint8_t address, uint8_t offset, std::span<const uint8_t> bytes) {
  if (bytes.empty() || (bytes.size() > kMaxWrite)) {
    return Result::kFailed;
  }
  if (!begin()) {
    return Result::kBusy;
  }

  // The offset and the bytes in one transaction, which stops on a NACK.
  mmio_.write(kDcI2cTransaction0, kI2cStart | kI2cStop | kI2cStopOnNack |
                                      (static_cast<uint32_t>(1 + bytes.size()) << kI2cCountShift));
  mmio_.write(kDcI2cData, kI2cIndexWrite | (uint32_t{address} << 1) << kI2cDataShift);
  mmio_.write(kDcI2cData, uint32_t{offset} << kI2cDataShift);
  for (auto byte : bytes) {
    mmio_.write(kDcI2cData, uint32_t{byte} << kI2cDataShift);
  }
  auto result = run(1);
  end();
  return result;
}
} // namespace desktop::amdgpu
