/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU's address spaces
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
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
#include "mmu.h"

#include <algorithm>
#include <base/error.h>
#include <base/log.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <chrono>

namespace desktop::apple_gpu {
namespace {
// An address space's root in the table, with its place, which is what the GPU tags translations by.
constexpr uint64_t kValid = 1;
constexpr unsigned kSlotShift = 48;

// What each side writes to say it is there.
constexpr uint64_t kHere = 0x4b1d000000000002;

constexpr auto kMeetPeriod = std::chrono::milliseconds(10);
constexpr int kMeetTries = 100;

// How long the firmware may keep its turn, in nanoseconds: it holds it for a few instructions.
constexpr uint64_t kTurnPatience = 100 * 1000 * 1000;

// The most one call invalidates.
constexpr uint64_t kInvalidatedAtOnce = uint64_t{1} << 30;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds;
}
} // namespace

// What the driver and the firmware pass each other. Before either changes the table of address
// spaces it takes its turn, by Dekker's algorithm.
struct Mmu::Handoff {
  uint64_t driverHere;
  uint64_t firmwareHere;
  uint8_t driverWants;
  uint8_t firmwareWants;
  uint32_t turn;
  uint32_t space; // the one the firmware uses for a client's memory, if not zero or all ones
  struct Flush {
    uint64_t state;
    uint64_t address;
    uint64_t size;
  } flushes[kSpaces + 1];
  uint8_t unknown0;
  uint64_t unknown1;
};

// The driver's turn. The GPU is lost if the firmware never gives it up, so what is waited for then
// is only an end to the waiting.
class Mmu::Turn {
public:
  explicit Turn(Handoff &handoff) : handoff_(handoff) {
    auto deadline = now() + kTurnPatience;
    store<uint8_t>(handoff_.driverWants, 1);
    sync();
    while (load(handoff_.firmwareWants)) {
      if (load(handoff_.turn)) {
        store<uint8_t>(handoff_.driverWants, 0);
        while (load(handoff_.turn) && (now() < deadline)) {
        }
        store<uint8_t>(handoff_.driverWants, 1);
        sync();
      }
      if (now() >= deadline) {
        base::logError("The GPU's firmware does not let go of the table of address spaces.");
        break;
      }
    }
    sync();
  }
  ~Turn() {
    store<uint32_t>(handoff_.turn, 1);
    sync();
    store<uint8_t>(handoff_.driverWants, 0);
  }
  Turn(const Turn &) = delete;
  Turn &operator=(const Turn &) = delete;

private:
  Handoff &handoff_;
};

AddressSpace::AddressSpace(Mmu &mmu)
    : mmu_(mmu), root_([&] {
        auto table = mmu.tables_.take();
        if (!table) {
          base::raise(SystemCallError::kNoMemory);
        }
        return *table;
      }()),
      shared_(false), table_(mmu.tables_, root_, false) {}

AddressSpace::AddressSpace(Mmu &mmu, TableMemory shared)
    : mmu_(mmu), root_(shared), shared_(true), table_(mmu.tables_, root_, true) {}

AddressSpace::~AddressSpace() {
  if (!shared_) {
    mmu_.forget(*this);
    mmu_.tables_.give(root_);
  }
}

bool AddressSpace::map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
                       Protection protection) {
  auto mapped =
      table_.map(address, size, [&](uint64_t at) { return buffer.place(offset + at); }, protection);
  sync();
  return mapped;
}

bool AddressSpace::mapRegisters(uint64_t address, uint64_t physical, uint64_t size,
                                Protection protection) {
  auto mapped = table_.map(address, size, [&](uint64_t at) { return physical + at; }, protection);
  sync();
  return mapped;
}

bool AddressSpace::mapOver(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
                           Protection protection) {
  auto mapped =
      table_.map(address, size, [&](uint64_t) { return buffer.place(offset); }, protection);
  sync();
  return mapped;
}

// A translation every address space shares has no place of its own, and any will do.
void AddressSpace::unmap(uint64_t address, uint64_t size) {
  table_.unmap(address, size);
  if (shared_ || slot_) {
    mmu_.invalidate(slot_.value_or(0), address, size);
  }
}

Mmu::Mmu(base::DeviceRef device, Regions regions)
    : device_(device), regions_(std::move(regions)), tables_(device),
      shared_(*this,
              {regions_.shared.physical,
               reinterpret_cast<uint64_t *>(const_cast<uint8_t *>(regions_.shared.memory.base()))}),
      firmware_(*this) {}

Mmu::Handoff &Mmu::handoff() const {
  return *reinterpret_cast<Handoff *>(const_cast<uint8_t *>(regions_.handoff.memory.base()));
}

base::Async<bool> Mmu::start(base::Executor &executor) {
  static_assert(offsetof(Handoff, turn) == 20 && offsetof(Handoff, flushes) == 32 &&
                offsetof(Handoff, unknown1) == 1600);
  if ((regions_.handoff.memory.size() < sizeof(Handoff)) ||
      (regions_.spaces.memory.size() < kSpaces * 2 * sizeof(uint64_t)) ||
      (regions_.shared.memory.size() < kPage)) {
    failure_ = "the memory set aside for it is too small";
    co_return false;
  }
  auto &shared = handoff();
  store(shared.driverHere, kHere);
  store<uint32_t>(shared.space, 0);
  store<uint64_t>(shared.unknown1, 0);
  sync();

  auto timer = base::Timer::create();
  for (int tries = 0; load(shared.firmwareHere) != kHere; ++tries) {
    if (tries == kMeetTries) {
      failure_ = "its firmware does not run";
      co_return false;
    }
    timer.setAfter(kMeetPeriod);
    (void)co_await base::Awaitable(executor, timer.handle());
  }
  for (auto &flush : shared.flushes) {
    store<uint64_t>(flush.state, 0);
    store<uint64_t>(flush.address, 0);
    store<uint64_t>(flush.size, 0);
  }
  sync();

  Turn turn(shared);
  setSpace(0, firmware_.root() | kValid, shared_.root() | kValid);
  for (uint32_t slot = 1; slot < kSpaces; ++slot) {
    setSpace(slot, 0, 0);
  }
  co_return true;
}

void Mmu::setSpace(uint32_t slot, uint64_t lower, uint64_t upper) {
  auto *spaces = reinterpret_cast<uint64_t *>(const_cast<uint8_t *>(regions_.spaces.memory.base()));
  store(spaces[2 * slot], lower);
  store(spaces[2 * slot + 1], upper);
}

// A place is lost only to another that needs it, the one used longest ago first.
std::optional<uint32_t> Mmu::enter(AddressSpace &space) {
  if (!space.users_ && (!space.slot_ || (entered_[*space.slot_] != &space))) {
    std::optional<uint32_t> found;
    for (uint32_t slot = 1; slot < kSpaces; ++slot) {
      auto *holder = entered_[slot];
      if (!holder) {
        found = slot;
        break;
      }
      if (!holder->users_ && (!found || (holder->used_ < entered_[*found]->used_))) {
        found = slot;
      }
    }
    if (!found) {
      return std::nullopt;
    }
    if (auto *holder = entered_[*found]) {
      holder->slot_.reset();
    }
    entered_[*found] = &space;
    space.slot_ = found;
    {
      Turn turn(handoff());
      setSpace(*found, space.root() | kValid | (uint64_t{*found} << kSlotShift), 0);
    }
    invalidate(*found, 0, 0);
  }
  ++space.users_;
  space.used_ = ++uses_;
  return space.slot_;
}

void Mmu::leave(AddressSpace &space) { --space.users_; }

void Mmu::forget(AddressSpace &space) {
  if (space.slot_ && (entered_[*space.slot_] == &space)) {
    {
      Turn turn(handoff());
      setSpace(*space.slot_, 0, 0);
    }
    invalidate(*space.slot_, 0, 0);
    entered_[*space.slot_] = nullptr;
  }
}

void Mmu::invalidate(uint32_t slot, uint64_t address, uint64_t size) {
  uint64_t done = 0;
  do {
    auto part = std::min(size - done, kInvalidatedAtOnce);
    auto error = base::deviceInvalidate(device_.handle(), slot, address + done, part);
    if (error != SystemCallError::kSuccess) {
      base::logError("Could not invalidate the GPU's translations (%d).", static_cast<int>(error));
      return;
    }
    done += part;
  } while (done < size);
}
} // namespace desktop::apple_gpu
