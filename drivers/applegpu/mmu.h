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
#pragma once
#include "../registers/registers.h"
#include "memory.h"
#include "pagetable.h"

#include <array>
#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace desktop::apple_gpu {
class Mmu;

// The address spaces the GPU can have at once. The first is the firmware's.
constexpr uint32_t kSpaces = 64;

// What a client may map: all of the lower half but its first page and its last two, of which the
// firmware uses one.
constexpr uint64_t kClientStart = kPage;
constexpr uint64_t kFirmwarePage = kHalf - 2 * kPage;
constexpr uint64_t kClientEnd = kFirmwarePage;

// The driver's part of the upper half, which is one entry of the first table. The firmware's own is
// below it.
constexpr uint64_t kUpperStart = 0xffffffa000000000;
constexpr uint64_t kUpperEnd = 0xffffffb000000000;

// One half of an address space: a client's, or the one that is every address space's.
class AddressSpace {
public:
  // A client's.
  explicit AddressSpace(Mmu &mmu);
  // The one all share, whose first table is the boot loader's.
  AddressSpace(Mmu &mmu, TableMemory shared);
  ~AddressSpace();
  AddressSpace(const AddressSpace &) = delete;
  AddressSpace &operator=(const AddressSpace &) = delete;

  // Maps whole pages of `buffer` from `offset`, or whole pages that are not memory. The range has
  // to be empty. False if there is no memory for the tables.
  bool map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
           Protection protection);
  bool mapRegisters(uint64_t address, uint64_t physical, uint64_t size, Protection protection);
  // Maps the one page of `buffer` at `offset` at every page of the range.
  bool mapOver(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
               Protection protection);

  // Takes a range away, after which neither the GPU nor its firmware has it cached as a
  // translation. What the firmware has cached of the memory itself is not touched.
  void unmap(uint64_t address, uint64_t size);

  uint64_t entry(uint64_t address) const { return table_.entry(address); }
  uint64_t root() const { return root_.address; }

private:
  friend class Mmu;
  Mmu &mmu_;
  TableMemory root_;
  bool shared_;
  PageTable table_;

  // Where it was last in the table of address spaces, which it may have lost since.
  std::optional<uint32_t> slot_;
  uint32_t users_ = 0;
  uint64_t used_ = 0;
};

// The GPU's MMU. Its address spaces are in a table the GPU and its firmware share with the driver,
// which takes turns with the firmware to change it. See drivers/applegpu/README.md#address-spaces.
class Mmu {
public:
  // The memory the boot loader set aside: what the driver and the firmware pass each other, the
  // table of address spaces, and the first table of the half every one of them shares.
  struct Region {
    drivers::Registers memory;
    uint64_t physical = 0;
  };
  struct Regions {
    Region handoff;
    Region spaces;
    Region shared;
  };

  Mmu(base::DeviceRef device, Regions regions);

  // Meets the firmware, which has to be running, and gives it its address space. False for the
  // reason failure() gives.
  base::Async<bool> start(base::Executor &executor);
  const std::string &failure() const { return failure_; }

  AddressSpace &shared() { return shared_; }
  AddressSpace &firmware() { return firmware_; }
  uint64_t spaces() const { return regions_.spaces.physical; }

  // Puts an address space in the table for as long as anything of it is in use, in the place it had
  // if that is still its own. Nothing if all are in use.
  std::optional<uint32_t> enter(AddressSpace &space);
  void leave(AddressSpace &space);

private:
  friend class AddressSpace;
  struct Handoff;
  class Turn;

  Handoff &handoff() const;
  void setSpace(uint32_t slot, uint64_t lower, uint64_t upper);
  void forget(AddressSpace &space);
  void invalidate(uint32_t slot, uint64_t address, uint64_t size);

  base::DeviceRef device_;
  Regions regions_;
  Tables tables_;
  std::string failure_;
  std::array<AddressSpace *, kSpaces> entered_{};
  uint64_t uses_ = 0;
  AddressSpace shared_;
  AddressSpace firmware_;
};
} // namespace desktop::apple_gpu
