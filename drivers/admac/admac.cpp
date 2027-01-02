/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The DMA controllers of a Mac's sound
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from OpenBSD's sys/arch/arm64/dev/apldma.c.
 *
 * Copyright (c) 2022 Mark Kettenis <kettenis@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "admac.h"

#include <initializer_list>

namespace desktop::admac {
namespace {
// The controller's: a bit for each pair of channels starts or stops those of one direction.
constexpr size_t kStart = 0x00;
constexpr size_t kStop = 0x04;
constexpr size_t kToMemory = 0x08;

// How much memory it has for the channels that go to memory.
constexpr size_t kMemoryToMemory = 0x98;

// A channel's.
constexpr size_t kControl = 0x00;
constexpr uint32_t kControlReset = 1u << 0;
constexpr size_t kStatus = 0x10;
constexpr size_t kInterrupts = 0x20;
constexpr uint32_t kDone = 1u << 0;
constexpr uint32_t kError = 1u << 6;
constexpr size_t kWidth = 0x40;
constexpr unsigned kWidthFrameShift = 4;

// Its part of the controller's own memory, and how much of that it fills, in samples: how far it
// may run ahead, and when it fetches more.
constexpr size_t kBuffer = 0x50;
constexpr uint32_t kBufferSize = 2048;
constexpr size_t kBurst = 0x54;
constexpr uint32_t kBurstLimit = 0x30;
constexpr uint32_t kBurstThreshold = 0x18;

// What it was given and what it says of it are queues of four, each entry four words.
constexpr size_t kGiven = 0x70;
constexpr size_t kReported = 0x74;
constexpr uint32_t kQueueEmpty = 1u << 8;
constexpr uint32_t kQueueFull = 1u << 9;
constexpr uint32_t kQueueError = 1u << 10;
constexpr unsigned kEntryWords = 4;
constexpr uint32_t kReportWanted = 1u << 16;
constexpr unsigned kOutputs = 4;
} // namespace

std::optional<unsigned> connectedOutput(std::span<const uint32_t> interrupts) {
  for (unsigned output = 0; (output < kOutputs) && (output < interrupts.size()); ++output) {
    if (interrupts[output]) {
      return output;
    }
  }
  return std::nullopt;
}

unsigned placesToMemory(drivers::RegisterBlock &registers) {
  return registers.read(kMemoryToMemory) / kBufferSize;
}

void Channel::prepare(Frame frame, Word word) {
  stop();
  auto width = static_cast<uint32_t>(word);
  auto bytes = (word == Word::k32) ? 4 : 2;
  registers_.write(at(kWidth), width | (static_cast<uint32_t>(frame) << kWidthFrameShift));
  registers_.write(at(kBuffer), (kBufferSize << 16) | (place_ * kBufferSize));
  registers_.write(at(kBurst), ((kBurstLimit * bytes) << 16) | (kBurstThreshold * bytes));
  registers_.write(at(kControl), kControlReset);
  registers_.write(at(kControl), 0);
  registers_.write(at(kStatus + output_ * 4), kDone | kError);
  registers_.write(at(kInterrupts + output_ * 4), kDone | kError);
}

bool Channel::give(uint64_t address, uint32_t bytes) {
  if (registers_.read(at(kGiven)) & kQueueFull) {
    return false;
  }
  registers_.write(descriptors(), static_cast<uint32_t>(address));
  registers_.write(descriptors(), static_cast<uint32_t>(address >> 32));
  registers_.write(descriptors(), bytes);
  registers_.write(descriptors(), kReportWanted);
  return true;
}

void Channel::start() {
  registers_.write(kStart + (toMemory() ? kToMemory : 0), 1u << (number_ / 2));
}

void Channel::stop() {
  registers_.write(kStop + (toMemory() ? kToMemory : 0), 1u << (number_ / 2));
  registers_.write(at(kInterrupts + output_ * 4), 0);
}

Channel::Progress Channel::look() {
  Progress progress;
  auto status = registers_.read(at(kStatus + output_ * 4));
  if (!status) {
    return progress;
  }
  registers_.write(at(kStatus + output_ * 4), status);
  progress.failed = status & kError;
  for (auto queue : {kGiven, kReported}) {
    if (registers_.read(at(queue)) & kQueueError) {
      registers_.write(at(queue), kQueueError);
      progress.failed = true;
    }
  }
  while ((progress.done <= kMostQueued) && !(registers_.read(at(kReported)) & kQueueEmpty)) {
    for (unsigned word = 0; word < kEntryWords; ++word) {
      (void)registers_.read(reports());
    }
    ++progress.done;
  }
  return progress;
}
} // namespace desktop::admac
