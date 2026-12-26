/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   High Definition Audio codec commands
 *   Desktop Drivers
 **********************************************************/
#include "commands.h"

#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace desktop::hda {
namespace {
using namespace std::chrono_literals;
constexpr size_t kPageSize = 4096;
constexpr size_t kCorbBase = 0x40, kCorbWrite = 0x48, kCorbRead = 0x4a;
constexpr size_t kCorbControl = 0x4c, kCorbStatus = 0x4d, kCorbSize = 0x4e;
constexpr size_t kRirbBase = 0x50, kRirbWrite = 0x58, kRirbCount = 0x5a;
constexpr size_t kRirbControl = 0x5c, kRirbStatus = 0x5d, kRirbSize = 0x5e;
constexpr uint8_t kRun = 2, kRirbInterrupt = 1;
constexpr uint8_t kCorbFailed = 1, kResponse = 1, kRirbOverrun = 4;
constexpr uint16_t kPointerReset = 0x8000;
constexpr uint32_t kUnsolicited = 0x10;

void require(bool condition, const char *reason) {
  if (!condition)
    throw std::runtime_error(reason);
}
base::Async<bool> pause(base::Executor &executor, std::chrono::microseconds time) {
  auto timer = base::Timer::create();
  timer.setAfter(time);
  co_return co_await base::Awaitable(executor, timer.handle()) == SystemCallError::kSuccess;
}
} // namespace

// The largest of its sizes a ring has.
uint16_t CommandRings::setSize(size_t offset) {
  auto capability = read<uint8_t>(offset);
  uint8_t selected = capability & 0x40 ? 2 : capability & 0x20 ? 1 : 0;
  require(capability & (0x10 << selected), "HDA command ring size is unsupported");
  write<uint8_t>(offset, selected);
  return selected == 2 ? 256 : selected == 1 ? 16 : 2;
}

base::Async<bool> CommandRings::start() {
  memset(pages_, 0, kBytes);
  commands_ = setSize(kCorbSize);
  responses_ = setSize(kRirbSize);
  auto writeAddress = [&](size_t offset, uint64_t value) {
    write<uint32_t>(offset, static_cast<uint32_t>(value));
    write<uint32_t>(offset + 4, static_cast<uint32_t>(value >> 32));
  };
  writeAddress(kCorbBase, address_);
  writeAddress(kRirbBase, address_ + kPageSize);
  // Both rings start again from entry zero, and so must the places in them kept here: reading the
  // zeroed response ring from where the last commands left them would take each empty entry for a
  // reply of zero from codec 0.
  written_ = 0;
  taken_ = 0;
  write<uint16_t>(kCorbWrite, 0);
  write<uint16_t>(kCorbRead, kPointerReset);
  // Reset the read pointer, then clear the reset bit before publishing commands.
  require(co_await pause(executor_, 1ms), "HDA CORB reset timer failed");
  write<uint16_t>(kCorbRead, 0);
  auto deadline = base::MonotonicClock::now() + 100ms;
  while (read<uint16_t>(kCorbRead) & 0x80ff) {
    require(base::MonotonicClock::now() < deadline && !gone_ && co_await pause(executor_, 100us),
            "HDA CORB pointer did not reset");
  }
  write<uint16_t>(kRirbWrite, kPointerReset);
  write<uint16_t>(kRirbCount, 1);
  write<uint8_t>(kCorbStatus, kCorbFailed);
  write<uint8_t>(kRirbStatus, kResponse | kRirbOverrun);
  write<uint8_t>(kRirbControl, kRun | kRirbInterrupt);
  write<uint8_t>(kCorbControl, kRun);
  co_return true;
}

void CommandRings::stop() {
  commands_ = 0;
  write<uint8_t>(kCorbControl, 0);
  write<uint8_t>(kRirbControl, 0);
}

bool CommandRings::stopped() const {
  return !((read<uint8_t>(kCorbControl) | read<uint8_t>(kRirbControl)) & kRun);
}

void CommandRings::take() {
  require(!(read<uint8_t>(kCorbStatus) & kCorbFailed) &&
              !(read<uint8_t>(kRirbStatus) & kRirbOverrun),
          "HDA command ring reported a DMA error or overrun");
  auto end = static_cast<uint16_t>(read<uint16_t>(kRirbWrite) & 0xff);
  require(end < responses_, "HDA response pointer is out of range");
  std::atomic_thread_fence(std::memory_order_acquire);
  while (taken_ != end) {
    taken_ = static_cast<uint16_t>((taken_ + 1) % responses_);
    auto *entry = reinterpret_cast<volatile uint32_t *>(pages_ + kPageSize) + taken_ * 2;
    uint32_t response = entry[0], from = entry[1];
    auto codec = static_cast<uint8_t>(from & 0xf);
    if (from & kUnsolicited) {
      if (unsolicited)
        unsolicited(codec, response);
    } else if (codec == asked_) {
      reply_ = response;
    }
  }
}

void CommandRings::interrupt() {
  if (read<uint8_t>(kRirbStatus) & kResponse) {
    write<uint8_t>(kRirbStatus, kResponse);
    take();
  }
}

base::Async<uint32_t> CommandRings::send(uint8_t codec, uint8_t node, uint16_t verb,
                                         uint16_t payload) {
  require(!gone_ && commands_, "HDA device is unavailable");
  asked_ = codec;
  reply_.reset();
  written_ = static_cast<uint16_t>((written_ + 1) % commands_);
  reinterpret_cast<volatile uint32_t *>(pages_)[written_] =
      uint32_t{codec} << 28 | uint32_t{node} << 20 | uint32_t{verb} << 8 | payload;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  write<uint16_t>(kCorbWrite, written_);
  auto deadline = base::MonotonicClock::now() + 100ms;
  do {
    require(!gone_, "HDA device disappeared during a codec command");
    take();
    if (reply_) {
      // Clear the response threshold before issuing another command.
      write<uint8_t>(kRirbStatus, kResponse);
      co_return *std::exchange(reply_, std::nullopt);
    }
    require(co_await pause(executor_, 100us), "HDA command timer failed");
  } while (base::MonotonicClock::now() < deadline);
  base::logError("%s: codec %u node %#x verb %#x payload %#x timed out (CORB %u/%u, RIRB %u).",
                 name_.c_str(), codec, node, verb, payload, written_, read<uint16_t>(kCorbRead),
                 read<uint16_t>(kRirbWrite));
  throw std::runtime_error("HDA codec command timed out");
}
} // namespace desktop::hda
