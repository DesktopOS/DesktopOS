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
#include "pagetable.h"

#include <algorithm>

namespace desktop::apple_gpu {
namespace {
constexpr unsigned kPageShift = 14;
constexpr unsigned kLevelShift = 11;
constexpr size_t kEntries = size_t{1} << kLevelShift;
constexpr int kLevels = 3;

// An entry for a page or a table, and one that holds for a single address space.
constexpr uint64_t kPresent = 3;
constexpr uint64_t kOneSpace = 1u << 11;

// The address's place in the table of a level, counted from the last.
constexpr size_t indexAt(uint64_t address, int level) {
  return ((address & (kHalf - 1)) >> (kPageShift + static_cast<unsigned>(level) * kLevelShift)) &
         (kEntries - 1);
}

// The GPU walks the tables whenever it likes, so an entry is written whole, after what it leads to.
void store(uint64_t &entry, uint64_t value) { __atomic_store_n(&entry, value, __ATOMIC_RELEASE); }
} // namespace

PageTable::PageTable(TableSource &source, TableMemory root, bool global)
    : source_(source), root_{root, {}}, kind_(global ? kPresent : (kPresent | kOneSpace)) {
  root_.below.resize(kEntries);
}

PageTable::~PageTable() {
  for (size_t i = 0; i < kEntries; ++i) {
    if (root_.below[i]) {
      store(root_.memory.entries[i], 0);
      release(*root_.below[i]);
    }
  }
}

void PageTable::release(Table &table) {
  for (auto &below : table.below) {
    if (below) {
      release(*below);
    }
  }
  source_.give(table.memory);
}

PageTable::Table *PageTable::leaf(uint64_t address, bool make) {
  auto *table = &root_;
  for (int level = kLevels - 1; level > 0; --level) {
    auto index = indexAt(address, level);
    auto &below = table->below[index];
    if (!below) {
      if (!make || table->memory.entries[index]) {
        return nullptr;
      }
      auto memory = source_.take();
      if (!memory) {
        return nullptr;
      }
      below = std::make_unique<Table>();
      below->memory = *memory;
      if (level > 1) {
        below->below.resize(kEntries);
      }
      store(table->memory.entries[index], memory->address | kPresent);
    }
    table = below.get();
  }
  return table;
}

bool PageTable::map(uint64_t address, uint64_t size,
                    const std::function<uint64_t(uint64_t offset)> &place, Protection protection) {
  constexpr uint64_t kTableReach = kPage << kLevelShift;
  for (auto at = address & ~(kTableReach - 1); at < address + size; at += kTableReach) {
    if (!leaf(at, true)) {
      return false;
    }
  }
  for (uint64_t offset = 0; offset < size;) {
    auto *table = leaf(address + offset, false);
    for (auto index = indexAt(address + offset, 0); (index < kEntries) && (offset < size);
         ++index, offset += kPage) {
      store(table->memory.entries[index], place(offset) | protection.bits | kind_);
    }
  }
  return true;
}

void PageTable::unmap(uint64_t address, uint64_t size) {
  for (uint64_t offset = 0; offset < size;) {
    auto index = indexAt(address + offset, 0);
    auto count = std::min<uint64_t>(kEntries - index, (size - offset) / kPage);
    if (auto *table = leaf(address + offset, false)) {
      for (uint64_t i = 0; i < count; ++i) {
        store(table->memory.entries[index + i], 0);
      }
    }
    offset += count * kPage;
  }
}

uint64_t PageTable::entry(uint64_t address) const {
  const auto *table = &root_;
  for (int level = kLevels - 1; level > 0; --level) {
    table = table->below[indexAt(address, level)].get();
    if (!table) {
      return 0;
    }
  }
  return table->memory.entries[indexAt(address, 0)];
}
} // namespace desktop::apple_gpu
