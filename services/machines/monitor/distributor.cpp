/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GIC's distributor
 *   Desktop Machines Service
 **********************************************************/
#include "distributor.h"
#include <utility>

namespace desktop::machines::monitor {
namespace {
// GICD_CTLR: the two groups enabled, and affinity routing, which is always on. DS reads as one, as
// on a distributor with one security state.
constexpr uint32_t kEnableGroup0 = 1 << 0;
constexpr uint32_t kEnableGroup1 = 1 << 1;
constexpr uint32_t kAffinityRouting = 1 << 4;
constexpr uint32_t kSecurityDisabled = 1 << 6;

// GICD_IROUTER: to any processor rather than the one named.
constexpr uint64_t kAnyProcessor = uint64_t{1} << 31;

constexpr unsigned kPrivate = 32;
} // namespace

Distributor::Distributor(std::function<void(uint32_t, uint32_t, uint8_t)> deliver)
    : deliver_(std::move(deliver)) {}

uint64_t Distributor::read(uint64_t offset, unsigned size) {
  // A register of one bit, or two, for each interrupt, with the processors' own in its first word.
  auto bits = [&](const uint32_t *words, uint64_t start) -> uint64_t {
    auto word = (offset - start) / 4;
    return ((word == 0) || (word >= kInterrupts / 32)) ? 0 : words[word];
  };

  if ((offset >= 0x0400) && (offset < 0x0400 + kInterrupts)) {
    uint64_t value = 0;
    for (unsigned i = 0; (i < size) && (offset - 0x0400 + i < kInterrupts); ++i) {
      auto id = static_cast<unsigned>(offset - 0x0400 + i);
      value |= uint64_t{(id < kPrivate) ? uint8_t{0} : priorities_[id]} << (i * 8);
    }
    return value;
  }
  if ((offset >= 0x6000 + kPrivate * 8) && (offset < 0x6000 + kInterrupts * 8)) {
    auto route = routes_[(offset - 0x6000) / 8];
    return (offset % 8) ? route >> 32 : ((size == 8) ? route : static_cast<uint32_t>(route));
  }

  switch (offset & ~uint64_t{3}) {
  case 0x0000: // GICD_CTLR
    return control_ | kSecurityDisabled;
  case 0x0004: // GICD_TYPER: 10 bits of interrupt ID, and the lines this has
    return (9u << 19) | (kInterrupts / 32 - 1);
  case 0x0008: // GICD_IIDR: Arm's
    return 0x0300043b;
  case 0xffe8: // GICD_PIDR2: architecture version 3
    return 0x3b;
  default:
    break;
  }
  if ((offset >= 0x0080) && (offset < 0x0100)) {
    return bits(groups_, 0x0080);
  }
  if ((offset >= 0x0100) && (offset < 0x0200)) {
    return bits(enabled_, (offset < 0x0180) ? 0x0100 : 0x0180);
  }
  if ((offset >= 0x0200) && (offset < 0x0300)) {
    return bits(pending_, (offset < 0x0280) ? 0x0200 : 0x0280);
  }
  if ((offset >= 0x0c00) && (offset < 0x0c00 + kInterrupts / 4)) {
    auto word = (offset - 0x0c00) / 4;
    return (word < 2) ? 0 : configuration_[word];
  }
  return 0;
}

void Distributor::write(uint64_t offset, unsigned size, uint64_t value) {
  auto bits = static_cast<uint32_t>(value);
  auto word = [&](uint64_t start) -> unsigned {
    auto at = (offset - start) / 4;
    return ((at == 0) || (at >= kInterrupts / 32)) ? 0 : static_cast<unsigned>(at);
  };

  if ((offset >= 0x0400) && (offset < 0x0400 + kInterrupts)) {
    for (unsigned i = 0; (i < size) && (offset - 0x0400 + i < kInterrupts); ++i) {
      auto id = static_cast<unsigned>(offset - 0x0400 + i);
      if (id >= kPrivate) {
        priorities_[id] = static_cast<uint8_t>(value >> (i * 8));
      }
    }
    return;
  }
  if ((offset >= 0x6000 + kPrivate * 8) && (offset < 0x6000 + kInterrupts * 8)) {
    auto &route = routes_[(offset - 0x6000) / 8];
    if (size == 8) {
      route = value;
    } else if (offset % 8) {
      route = (route & 0xffffffff) | (uint64_t{bits} << 32);
    } else {
      route = (route & ~uint64_t{0xffffffff}) | bits;
    }
    return;
  }

  if (offset == 0x0000) {
    control_ = bits & (kEnableGroup0 | kEnableGroup1 | kAffinityRouting);
    control_ |= kAffinityRouting;
  } else if ((offset >= 0x0080) && (offset < 0x0100)) {
    if (auto at = word(0x0080)) {
      groups_[at] = bits;
    }
    return;
  } else if ((offset >= 0x0100) && (offset < 0x0180)) {
    if (auto at = word(0x0100)) {
      enabled_[at] |= bits;
    }
  } else if ((offset >= 0x0180) && (offset < 0x0200)) {
    if (auto at = word(0x0180)) {
      enabled_[at] &= ~bits;
    }
    return;
  } else if ((offset >= 0x0200) && (offset < 0x0280)) {
    if (auto at = word(0x0200)) {
      pending_[at] |= bits;
    }
  } else if ((offset >= 0x0280) && (offset < 0x0300)) {
    if (auto at = word(0x0280)) {
      pending_[at] &= ~bits;
    }
    return;
  } else if ((offset >= 0x0c00) && (offset < 0x0c00 + kInterrupts / 4)) {
    auto at = (offset - 0x0c00) / 4;
    if (at >= 2) {
      configuration_[at] = bits;
    }
    return;
  } else {
    return;
  }

  // What waited for its interrupt, or the distributor, to be enabled goes now.
  for (unsigned id = kPrivate; id < kInterrupts; ++id) {
    if (pending_[id / 32] & (1u << (id % 32))) {
      deliver(id);
    }
  }
}

void Distributor::save(Saved &saved) const {
  saved.put(control_).put(groups_).put(enabled_).put(pending_).put(configuration_);
  saved.put(priorities_).put(routes_);
}

bool Distributor::load(Loaded &loaded) {
  return loaded.get(control_) && loaded.get(groups_) && loaded.get(enabled_) &&
         loaded.get(pending_) && loaded.get(configuration_) && loaded.get(priorities_) &&
         loaded.get(routes_);
}

void Distributor::raise(unsigned id) {
  if ((id >= kPrivate) && (id < kInterrupts)) {
    pending_[id / 32] |= 1u << (id % 32);
    deliver(id);
  }
}

void Distributor::deliver(unsigned id) {
  if (!enabled(id) || !(control_ & kEnableGroup1)) {
    return;
  }
  pending_[id / 32] &= ~(1u << (id % 32));
  auto route = routes_[id];
  uint32_t processor = 0;
  if (!(route & kAnyProcessor)) {
    processor = static_cast<uint32_t>(((route >> 8) & 0xff) * 16 + (route & 0xff));
  }
  deliver_(processor, id, priorities_[id]);
}
} // namespace desktop::machines::monitor
