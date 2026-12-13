/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's I/O APIC
 *   Desktop Machines Service
 **********************************************************/
#include "ioapic.h"
#include <utility>

namespace desktop::machines::monitor {
namespace {
// The registers the window at kWindow reaches, by the number written at kSelect.
constexpr uint64_t kSelect = 0x00;
constexpr uint64_t kWindow = 0x10;
constexpr uint32_t kIdentity = 0x00;
constexpr uint32_t kVersion = 0x01;
constexpr uint32_t kArbitration = 0x02;
constexpr uint32_t kFirstEntry = 0x10;

// A redirection entry's fields.
constexpr uint64_t kMasked = uint64_t{1} << 16;
constexpr uint64_t kLogical = uint64_t{1} << 11;
constexpr uint64_t kReadOnly = (uint64_t{1} << 12) | (uint64_t{1} << 14);
} // namespace

IoApic::IoApic(uint8_t id, std::function<void(uint32_t processor, uint8_t vector)> deliver)
    : deliver_(std::move(deliver)), id_(id) {
  for (auto &entry : entries_) {
    entry = kMasked;
  }
}

uint32_t IoApic::read(uint64_t offset) {
  if (offset == kSelect) {
    return selected_;
  }
  if (offset != kWindow) {
    return 0;
  }
  switch (selected_) {
  case kIdentity:
    return id_ << 24;
  case kVersion:
    return ((kPins - 1) << 16) | 0x11;
  case kArbitration:
    return id_ << 24;
  default:
    break;
  }
  auto index = selected_ - kFirstEntry;
  if ((selected_ < kFirstEntry) || (index / 2 >= kPins)) {
    return 0;
  }
  auto entry = entries_[index / 2];
  return static_cast<uint32_t>((index & 1) ? (entry >> 32) : entry);
}

void IoApic::write(uint64_t offset, uint32_t value) {
  if (offset == kSelect) {
    selected_ = value & 0xff;
    return;
  }
  if (offset != kWindow) {
    return;
  }
  if (selected_ == kIdentity) {
    id_ = (value >> 24) & 0xf;
    return;
  }
  auto index = selected_ - kFirstEntry;
  if ((selected_ < kFirstEntry) || (index / 2 >= kPins)) {
    return;
  }
  auto pin = index / 2;
  auto &entry = entries_[pin];
  if (index & 1) {
    entry = (entry & 0xffffffff) | (uint64_t{value} << 32);
  } else {
    entry = (entry & ~uint64_t{0xffffffff}) | (value & ~kReadOnly);
  }
  if (pending_[pin] && !(entry & kMasked)) {
    deliver(pin);
  }
}

void IoApic::save(Saved &saved) const { saved.put(id_).put(selected_).put(entries_).put(pending_); }

bool IoApic::load(Loaded &loaded) {
  return loaded.get(id_) && loaded.get(selected_) && loaded.get(entries_) && loaded.get(pending_);
}

void IoApic::raise(unsigned pin) {
  if (pin >= kPins) {
    return;
  }
  if (entries_[pin] & kMasked) {
    pending_[pin] = true;
    return;
  }
  deliver(pin);
}

void IoApic::deliver(unsigned pin) {
  pending_[pin] = false;
  auto entry = entries_[pin];
  auto vector = static_cast<uint8_t>(entry);
  auto mode = (entry >> 8) & 7;
  // Fixed and lowest priority are interrupts; the other modes ask for what a processor here cannot
  // take.
  if ((vector < 16) || (mode > 1)) {
    return;
  }
  // Linux addresses processors physically when it has no interrupt remapping, and logical or
  // broadcast destinations go to the first processor.
  uint32_t destination = (entry >> 56) & 0xff;
  if ((entry & kLogical) || (destination == 0xff)) {
    destination = 0;
  }
  deliver_(destination, vector);
}
} // namespace desktop::machines::monitor
