/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The rings a coprocessor shares with its driver
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the display driver of Asahi Linux, drivers/gpu/drm/apple, under its MIT license.
 * Copyright 2021 Alyssa Rosenzweig
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "rings.h"

#include <cstring>

namespace desktop::rtkit {
namespace {
// A message's kind is its highest 16 bits. The driver says that it is there, is asked for memory,
// is told where in it each ring is, and says to start. Some coprocessors say that they are there
// too.
constexpr unsigned kKindShift = 48;
constexpr uint64_t kHello = 0x80;
constexpr uint64_t kHelloBack = 0xa0;
constexpr uint64_t kWantMemory = 0x89;
constexpr uint64_t kMemory = 0xa1;
constexpr uint64_t kSendingRing = 0x8a;
constexpr uint64_t kReceivingRing = 0x8b;
constexpr uint64_t kPlaced = 0x8c;
constexpr uint64_t kStart = 0xa3;
constexpr uint64_t kStarted = 0x86;
constexpr uint64_t kSent = 0xa2;
constexpr uint64_t kReceived = 0x85;

// What its other bits are, where sizes and places are in units of 64 bytes.
constexpr uint64_t kField = 0xffff;
constexpr unsigned kSizeShift = 16;
constexpr unsigned kPlaceShift = 32;
constexpr size_t kUnit = 64;

// A ring's header: the size of what follows it, and how far its reader and its writer are.
constexpr size_t kRingSize = 0x00;
constexpr size_t kRingRead = 0x40;
constexpr size_t kRingWritten = 0x80;
constexpr size_t kRingHeader = 0xc0;

// What an entry begins with, which the always-on processor writes another of.
constexpr uint32_t kEntryMagic = 0x20504f49;         // "IOP "
constexpr uint32_t kAlwaysOnEntryMagic = 0x20504f41; // "AOP "
constexpr bool begins(uint32_t magic) {
  return (magic == kEntryMagic) || (magic == kAlwaysOnEntryMagic);
}

#pragma pack(push, 1)
struct EntryHeader {
  uint32_t magic;
  uint32_t size;
  uint32_t channel;
  uint32_t kind;
};
#pragma pack(pop)

template <typename Value> Value read(const uint8_t *at) {
  Value value;
  std::memcpy(&value, at, sizeof(value));
  return value;
}

constexpr uint64_t message(uint64_t kind, uint64_t rest = 0) { return (kind << kKindShift) | rest; }
constexpr size_t units(size_t size) { return (size + kUnit - 1) & ~(kUnit - 1); }
} // namespace

bool Rings::fail(const char *why) {
  failure_ = why;
  return false;
}

void Rings::start() { host_.send(message(kHello)); }

bool Rings::take(uint64_t given) {
  switch (given >> kKindShift) {
  case kHello:
    host_.send(message(kHelloBack));
    return true;
  case kHelloBack:
  case kPlaced:
    return true;
  case kWantMemory:
    return give(given);
  case kSendingRing:
    return place(given, sending_);
  case kReceivingRing:
    return place(given, receiving_);
  case kStarted:
    ready_ = true;
    return true;
  case kReceived:
    return receive();
  default:
    return fail("a message of no kind there is");
  }
}

bool Rings::give(uint64_t given) {
  if (memory_) {
    return fail("for memory twice");
  }
  memorySize_ = ((given >> kSizeShift) & kField) * kUnit;
  memoryTag_ = static_cast<uint16_t>(given & kField);
  memory_ = host_.allocate(memorySize_);
  if (!memory_) {
    return fail("for memory there is none of");
  }
  host_.send(message(kMemory, memory_->address));
  return true;
}

bool Rings::place(uint64_t given, Ring &ring) {
  auto at = ((given >> kPlaceShift) & kField) * kUnit;
  auto size = ((given >> kSizeShift) & kField) * kUnit;
  if (!memory_ || ((given & kField) != memoryTag_) || ring.size || (size <= kRingHeader) ||
      (size > memorySize_) || (at > memorySize_ - size)) {
    return fail("a ring where there is no memory");
  }
  host_.fence();
  ring.header = memory_->bytes + at;
  if (read<uint32_t>(ring.header + kRingSize) != size - kRingHeader) {
    return fail("a ring of two sizes");
  }
  ring.entries = ring.header + kRingHeader;
  ring.size = static_cast<uint32_t>(size - kRingHeader);
  if (sending_.size && receiving_.size) {
    host_.send(message(kStart));
  }
  return true;
}

bool Rings::receive() {
  if (!receiving_.size) {
    return fail("an entry before there was a ring");
  }
  for (;;) {
    std::optional<Entry> entry;
    if (!next(entry)) {
      return false;
    }
    if (!entry) {
      return true;
    }
    if (!host_.take(*entry)) {
      return false;
    }
  }
}

// Takes the next entry out of the ring, if there is one. One that did not fit before the ring's end
// has its header there and is at the ring's start, whole.
bool Rings::next(std::optional<Entry> &entry) {
  auto at = read<uint32_t>(receiving_.header + kRingRead);
  if (at == read<uint32_t>(receiving_.header + kRingWritten)) {
    return true;
  }
  host_.fence();

  EntryHeader header{};
  auto fits = [&] {
    if ((receiving_.size < sizeof(header)) || (at > receiving_.size - sizeof(header))) {
      return false;
    }
    header = read<EntryHeader>(receiving_.entries + at);
    return begins(header.magic) && (header.size <= receiving_.size - sizeof(header) - at);
  };
  if (!fits()) {
    if (!begins(header.magic)) {
      return fail("something that is no entry");
    }
    at = 0;
    if (!fits()) {
      return fail("an entry larger than the ring");
    }
  }
  entry.emplace();
  entry->channel = header.channel;
  entry->kind = header.kind;
  auto bytes = receiving_.entries + at + sizeof(header);
  entry->bytes.assign(bytes, bytes + header.size);

  auto after = static_cast<uint32_t>(units(at + sizeof(header) + header.size));
  if (after >= receiving_.size) {
    after = 0;
  }
  host_.fence();
  std::memcpy(receiving_.header + kRingRead, &after, sizeof(after));
  return true;
}

// An entry that does not fit before the ring's end goes to its start, and its header is where it
// would have been too.
bool Rings::put(uint32_t channel, uint32_t kind, std::span<const uint8_t> header,
                std::span<const uint8_t> payload) {
  if (!sending_.size) {
    return false;
  }
  auto read_ = read<uint32_t>(sending_.header + kRingRead);
  auto at = read<uint32_t>(sending_.header + kRingWritten);
  EntryHeader entry{kEntryMagic, static_cast<uint32_t>(header.size() + payload.size()), channel,
                    kind};
  auto whole = units(sizeof(entry) + entry.size);
  if ((at > sending_.size - sizeof(entry)) || (read_ >= sending_.size)) {
    return false;
  }

  // The writer never catches up with the reader, which would read as a ring with nothing in it.
  auto wraps = (at >= read_) && (whole > sending_.size - at);
  auto room = (at < read_) ? read_ - at - 1 : wraps ? (read_ ? read_ - 1 : 0) : sending_.size - at;
  auto after = (wraps ? 0 : at) + whole;
  if ((whole > room) || ((after == sending_.size) && !read_)) {
    return false;
  }
  if (wraps) {
    std::memcpy(sending_.entries + at, &entry, sizeof(entry));
    at = 0;
  }

  auto place = sending_.entries + at;
  std::memcpy(place, &entry, sizeof(entry));
  std::memcpy(place + sizeof(entry), header.data(), header.size());
  if (!payload.empty()) {
    std::memcpy(place + sizeof(entry) + header.size(), payload.data(), payload.size());
  }

  auto written = static_cast<uint32_t>((after == sending_.size) ? 0 : after);
  host_.fence();
  std::memcpy(sending_.header + kRingWritten, &written, sizeof(written));
  host_.send(message(kSent, written));
  return true;
}
} // namespace desktop::rtkit
