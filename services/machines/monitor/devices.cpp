/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's console, entropy and system image
 *   Desktop Machines Service
 **********************************************************/
#include "devices.h"
#include <base/log.h>
#include <base/system/random.h>
#include <utility>

namespace desktop::machines::monitor::virtio {
namespace {
// The console's queues: what Linux reads, then what it writes.
constexpr unsigned kTransmit = 1;

// A line longer than this is logged in pieces.
constexpr size_t kLongestLine = 512;
} // namespace

Console::Console(Memory &memory, std::function<void()> raise)
    : Device(kConsole, 0, 2, memory, std::move(raise)) {}

void Console::notified(unsigned index) {
  if (index != kTransmit) {
    return;
  }
  auto &transmit = queue(kTransmit);
  Chain chain;
  bool any = false;
  while (transmit.take(memory_, chain)) {
    for (auto &buffer : chain.readable) {
      add(buffer.data, buffer.size);
    }
    transmit.give(memory_, chain.head, 0);
    any = true;
  }
  if (any && transmit.interrupts(memory_)) {
    used();
  }
}

void Console::add(const uint8_t *bytes, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    auto byte = static_cast<char>(bytes[i]);
    if (byte == '\r') {
      continue;
    }
    if (byte != '\n') {
      line_ += byte;
      if (line_.size() < kLongestLine) {
        continue;
      }
    }
    base::logInfo("Linux: %s", line_.c_str());
    line_.clear();
  }
}

Entropy::Entropy(Memory &memory, std::function<void()> raise)
    : Device(kEntropy, 0, 1, memory, std::move(raise)) {}

void Entropy::notified(unsigned) {
  auto &requests = queue(0);
  Chain chain;
  bool any = false;
  while (requests.take(memory_, chain)) {
    uint32_t written = 0;
    for (auto &buffer : chain.writable) {
      if (base::randomRead(buffer.data, buffer.size, kDeadlineNever) != SystemCallError::kSuccess) {
        break;
      }
      written += buffer.size;
    }
    requests.give(memory_, chain.head, written);
    any = true;
  }
  if (any && requests.interrupts(memory_)) {
    used();
  }
}

PersistentMemory::PersistentMemory(Memory &memory, std::function<void()> raise, uint64_t address,
                                   uint64_t size)
    : Device(kPersistentMemory, 0, 1, memory, std::move(raise)), region_{address, size} {}

uint32_t PersistentMemory::configuration(uint64_t offset, unsigned size) {
  return field(region_, sizeof(region_), offset, size);
}

void PersistentMemory::notified(unsigned) {
  auto &requests = queue(0);
  Chain chain;
  bool any = false;
  while (requests.take(memory_, chain)) {
    // Every request is a flush, which succeeds: its answer is a zero.
    uint32_t answer = 0;
    auto written = chain.write(0, &answer, sizeof(answer));
    requests.give(memory_, chain.head, static_cast<uint32_t>(written));
    any = true;
  }
  if (any && requests.interrupts(memory_)) {
    used();
  }
}
} // namespace desktop::machines::monitor::virtio
