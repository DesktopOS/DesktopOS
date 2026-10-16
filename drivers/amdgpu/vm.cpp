/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU page tables
 *   Desktop Drivers
 **********************************************************/
#include "vm.h"

#include <cstring>

namespace desktop::amdgpu {
namespace {

// Each level's share of the address, from the root down.
constexpr unsigned kDirectoryShifts[] = {39, 30, 21};
constexpr unsigned kTableShift = 12;
constexpr uint64_t kIndexMask = 511;
// The physical address bits of an entry.
constexpr uint64_t kAddressMask = 0x0000fffffffff000ull;

uint64_t read64(const volatile uint8_t *at) {
  return uint64_t{read32(at)} | (uint64_t{read32(at + 4)} << 32);
}

void write64(volatile uint8_t *at, uint64_t value) {
  write32(at, static_cast<uint32_t>(value));
  write32(at + 4, static_cast<uint32_t>(value >> 32));
}
} // namespace

PageTables::PageTables(CarveOutHeap &heap) : heap_(heap) {
  auto root = heap_.allocate(kPageSize);
  if (root) {
    memset(const_cast<uint8_t *>(root->cpu), 0, kPageSize);
    tables_.push_back(*root);
  }
}

PageTables::~PageTables() {
  for (const auto &table : tables_) {
    heap_.free(table);
  }
}

volatile uint8_t *PageTables::entry(uint64_t address, bool add) {
  if (!valid()) {
    return nullptr;
  }

  auto *table = tables_.front().cpu;
  for (auto shift : kDirectoryShifts) {
    auto *slot = table + ((address >> shift) & kIndexMask) * 8;
    auto value = read64(slot);
    if (value & kValid) {
      table = heap_.at(value & kAddressMask);
      if (!table) {
        return nullptr;
      }
      continue;
    }

    if (!add) {
      return nullptr;
    }
    auto next = heap_.allocate(kPageSize);
    if (!next) {
      return nullptr;
    }
    memset(const_cast<uint8_t *>(next->cpu), 0, kPageSize);
    tables_.push_back(*next);
    write64(slot, next->physical | kValid);
    table = next->cpu;
  }
  return table + ((address >> kTableShift) & kIndexMask) * 8;
}

bool PageTables::map(uint64_t address, const CarveOutRange &pages, uint64_t flags) {
  if ((address % kPageSize) || (pages.physical % kPageSize) || (pages.size % kPageSize)) {
    return false;
  }

  for (size_t offset = 0; offset < pages.size; offset += kPageSize) {
    auto *slot = entry(address + offset, true);
    if (!slot) {
      return false;
    }
    write64(slot, ((pages.physical + offset) & kAddressMask) | flags);
  }
  publish();
  return true;
}

bool PageTables::map(uint64_t address, std::span<const uint64_t> frames, uint64_t flags) {
  if (address % kPageSize) {
    return false;
  }

  for (size_t index = 0; index < frames.size(); ++index) {
    if (frames[index] % kPageSize) {
      return false;
    }
    auto *slot = entry(address + index * kPageSize, true);
    if (!slot) {
      return false;
    }
    write64(slot, (frames[index] & kAddressMask) | flags);
  }
  publish();
  return true;
}

uint64_t PageTables::lookup(uint64_t address) {
  auto *slot = entry(address, false);
  return slot ? read64(slot) : 0;
}

void PageTables::unmap(uint64_t address, uint64_t size) {
  for (uint64_t offset = 0; offset < size; offset += kPageSize) {
    if (auto *slot = entry(address + offset, false)) {
      write64(slot, 0);
    }
  }
  publish();
}
} // namespace desktop::amdgpu
