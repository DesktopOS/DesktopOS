/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Page tables of an Apple GPU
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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::apple_gpu {
// The page of the GPU's MMU and of the firmware's, which is the largest the processor has as well.
constexpr uint64_t kPage = 0x4000;
constexpr uint64_t wholePages(uint64_t size) { return (size + kPage - 1) & ~(kPage - 1); }

// Each half of an address space is this large: the lower is a client's, and the upper the
// firmware's and the driver's, which every address space shares.
constexpr unsigned kAddressBits = 39;
constexpr uint64_t kHalf = uint64_t{1} << kAddressBits;

// Who may do what with a page, and how it is cached. The firmware runs on a processor of its own
// behind the same MMU, and the meaning of an entry's permission bits depends on which of the two
// uses it.
struct Protection {
  uint64_t bits = 0;
  bool operator==(const Protection &) const = default;
};

namespace protection {
enum class Owner : uint64_t { kBoth = 0, kFirmware = 1, kGpu = 2 };
enum class Cache : uint64_t { kCached = 0, kRegisters = 1, kUncached = 2 };

// The two execution bits are not about execution: with the owner they select one of the
// combinations below.
constexpr Protection make(Owner owner, bool user, bool privileged, Cache cache) {
  constexpr unsigned kCacheShift = 2;
  constexpr unsigned kOwnerShift = 6;
  constexpr uint64_t kAccessed = 1u << 10;
  constexpr uint64_t kPrivilegedNever = uint64_t{1} << 53;
  constexpr uint64_t kUserNever = uint64_t{1} << 54;
  constexpr uint64_t kGpuAccess = uint64_t{1} << 55;
  return {(static_cast<uint64_t>(cache) << kCacheShift) |
          (static_cast<uint64_t>(owner) << kOwnerShift) | kAccessed | kGpuAccess |
          (privileged ? kPrivilegedNever : 0) | (user ? kUserNever : 0)};
}

// The firmware's alone. What it shares with the processor it does not cache, and what it caches it
// has to be told to let go of before the memory is used for anything else.
constexpr auto kRegisters = make(Owner::kFirmware, true, false, Cache::kRegisters);
constexpr auto kRegistersRead = make(Owner::kFirmware, false, false, Cache::kRegisters);
constexpr auto kFirmwareShared = make(Owner::kFirmware, true, false, Cache::kUncached);
constexpr auto kFirmwareSharedRead = make(Owner::kFirmware, false, false, Cache::kUncached);
constexpr auto kFirmware = make(Owner::kFirmware, true, false, Cache::kCached);

// The firmware's and the GPU's.
constexpr auto kBothShared = make(Owner::kBoth, true, true, Cache::kUncached);
constexpr auto kBoth = make(Owner::kBoth, true, true, Cache::kCached);
constexpr auto kFirmwareGpuRead = make(Owner::kFirmware, true, true, Cache::kCached);

// The GPU's alone.
constexpr auto kGpu = make(Owner::kGpu, true, false, Cache::kUncached);
constexpr auto kGpuRead = make(Owner::kGpu, false, false, Cache::kUncached);
constexpr auto kGpuWrite = make(Owner::kGpu, false, true, Cache::kUncached);
} // namespace protection

// One page that holds a table: where the GPU finds it and where the driver does.
struct TableMemory {
  uint64_t address = 0;
  uint64_t *entries = nullptr;
};

// Where tables come from, zeroed, and go back to.
class TableSource {
public:
  virtual ~TableSource() = default;
  virtual std::optional<TableMemory> take() = 0;
  virtual void give(const TableMemory &table) = 0;
};

// The tables of one half of an address space: three levels of 2048 entries, of whose first the 39
// bits use eight. Tables are made as they are needed and kept until this goes. What the GPU has
// cached of an entry is the caller's to drop after one is changed or taken away.
class PageTable {
public:
  // `root` belongs to the caller and outlives this. Entries of a `global` table are every address
  // space's.
  PageTable(TableSource &source, TableMemory root, bool global);
  ~PageTable();
  PageTable(const PageTable &) = delete;
  PageTable &operator=(const PageTable &) = delete;

  // Maps [address, address + size), which has to be empty, in whole pages to where `place` says the
  // page at each offset is. False, with nothing mapped, if there is no memory for a table, or the
  // root's entry for the range was there before this was.
  bool map(uint64_t address, uint64_t size, const std::function<uint64_t(uint64_t offset)> &place,
           Protection protection);
  void unmap(uint64_t address, uint64_t size);

  // The entry of the page at `address`, or zero.
  uint64_t entry(uint64_t address) const;

private:
  struct Table {
    TableMemory memory;
    std::vector<std::unique_ptr<Table>> below;
  };

  // The last table for `address`, made if need be and asked for.
  Table *leaf(uint64_t address, bool make);
  void release(Table &table);

  TableSource &source_;
  Table root_;
  uint64_t kind_;
};
} // namespace desktop::apple_gpu
