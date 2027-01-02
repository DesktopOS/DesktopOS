/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the rings of a coprocessor's services
 *   Desktop Tools
 **********************************************************/
#include "rings.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
constexpr uint64_t kHello = 0x80;
constexpr uint64_t kWantMemory = 0x89;
constexpr uint64_t kDriversRing = 0x8a;
constexpr uint64_t kOwnRing = 0x8b;
constexpr uint64_t kMemory = 0xa1;
constexpr uint64_t kStart = 0xa3;
constexpr uint64_t kWrote = 0xa2;

constexpr uint64_t kTag = 0xcafe;
constexpr uint32_t kRingSize = 0x4000;
constexpr uint32_t kRingHeader = 0xc0;
constexpr uint32_t kEntries = kRingSize - kRingHeader;
constexpr uint32_t kRead = 0x40;
constexpr uint32_t kWritten = 0x80;
constexpr uint32_t kTheirs = 0;
constexpr uint32_t kOwn = 1;

// What the driver's entries begin with.
constexpr uint32_t kMagic = 0x20504f49;

struct Header {
  uint32_t magic;
  uint32_t size;
  uint32_t channel;
  uint32_t kind;
};

// Where after an entry the next is.
uint32_t following(uint32_t at, uint32_t size) {
  auto after = (at + sizeof(Header) + size + 63) & ~63u;
  return (after >= kEntries) ? 0 : static_cast<uint32_t>(after);
}
} // namespace

uint32_t Rings::word(uint32_t ring, uint32_t at) const {
  uint32_t value = 0;
  host_.reach(memory_ + ring * kRingSize + at, &value, sizeof(value), false);
  return value;
}

void Rings::setWord(uint32_t ring, uint32_t at, uint32_t value) const {
  host_.reach(memory_ + ring * kRingSize + at, &value, sizeof(value), true);
}

void Rings::put(uint32_t channel, uint32_t kind, const void *header, uint32_t headerLength,
                const void *payload, uint32_t length) {
  Header entry = {magic_, headerLength + length, channel, kind};
  auto at = word(kOwn, kWritten);
  auto entries = memory_ + kOwn * kRingSize + kRingHeader;
  if (at + sizeof(entry) + entry.size > kEntries) {
    host_.reach(entries + at, &entry, sizeof(entry), true);
    at = 0;
  }
  host_.reach(entries + at, &entry, sizeof(entry), true);
  host_.reach(entries + at + sizeof(entry), const_cast<void *>(header), headerLength, true);
  host_.reach(entries + at + sizeof(entry) + headerLength, const_cast<void *>(payload), length,
              true);
  auto after = following(at, entry.size);
  if (after == word(kOwn, kRead)) {
    fail("a coprocessor's services left unread, on endpoint", endpoint_);
  }
  setWord(kOwn, kWritten, after);
  host_.say(endpoint_, uint64_t{0x85} << 48);
}

void Rings::hearEntries() {
  for (;;) {
    auto at = word(kTheirs, kRead);
    if (at == word(kTheirs, kWritten)) {
      return;
    }
    auto entries = memory_ + kTheirs * kRingSize + kRingHeader;
    Header header;
    host_.reach(entries + at, &header, sizeof(header), false);
    if ((header.magic == kMagic) && (at + sizeof(header) + header.size > kEntries)) {
      at = 0;
      host_.reach(entries + at, &header, sizeof(header), false);
    }
    if ((header.magic != kMagic) || (header.size > kLongest)) {
      fail("an entry for a coprocessor's services that is not one, at", at);
    }
    Entry entry;
    entry.channel = header.channel;
    entry.kind = header.kind;
    entry.length = header.size;
    host_.reach(entries + at + sizeof(header), entry.bytes, header.size, false);
    setWord(kTheirs, kRead, following(at, header.size));
    host_.take(*this, entry);
  }
}

void Rings::hear(uint64_t message) {
  auto kind = message >> 48;
  constexpr uint64_t kUnits = kRingSize / 64;
  if ((kind == kHello) && !memory_) {
    host_.say(endpoint_, (uint64_t{0xa0} << 48) | 8);
    host_.say(endpoint_, (kWantMemory << 48) | (2 * kUnits << 16) | kTag);
  } else if ((kind == kMemory) && !memory_) {
    memory_ = message & 0xffffffffffff;
    for (auto ring = kTheirs; ring <= kOwn; ++ring) {
      for (uint32_t at = 0; at < kRingHeader; at += 4) {
        if (word(ring, at)) {
          fail("a coprocessor's services given memory that is not cleared, at", memory_);
        }
      }
      setWord(ring, 0, kEntries);
      host_.say(endpoint_, ((ring ? kOwnRing : kDriversRing) << 48) | (ring * kUnits << 32) |
                               (kUnits << 16) | kTag);
    }
  } else if ((kind == kStart) && memory_ && !running_) {
    running_ = true;
    host_.say(endpoint_, uint64_t{0x86} << 48);
    host_.begin(*this);
  } else if ((kind == kWrote) && running_) {
    hearEntries();
  } else {
    fail("a coprocessor's services told what they do not expect,", message);
  }
}
} // namespace desktop::macmodel
