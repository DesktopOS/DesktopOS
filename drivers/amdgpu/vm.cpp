/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

PageTables::PageTables(const CarveOutRange &pool) : pool_(pool) {
  memset(const_cast<uint8_t *>(pool_.cpu), 0, kPageSize);
  used_ = kPageSize;
}

volatile uint8_t *PageTables::next(volatile uint8_t *entry) {
  auto value = read64(entry);
  if (value & kValid) {
    auto physical = value & kAddressMask;
    return pool_.cpu + (physical - pool_.physical);
  }

  if (used_ + kPageSize > pool_.size) {
    return nullptr;
  }
  auto *table = pool_.cpu + used_;
  memset(const_cast<uint8_t *>(table), 0, kPageSize);
  write64(entry, (pool_.physical + used_) | kValid);
  used_ += kPageSize;
  return table;
}

bool PageTables::map(uint64_t address, const CarveOutRange &pages, uint64_t flags) {
  if ((address % kPageSize) || (pages.physical % kPageSize) || (pages.size % kPageSize)) {
    return false;
  }

  for (size_t offset = 0; offset < pages.size; offset += kPageSize) {
    auto virtualAddress = address + offset;
    auto *table = pool_.cpu;
    for (auto shift : kDirectoryShifts) {
      table = next(table + ((virtualAddress >> shift) & kIndexMask) * 8);
      if (!table) {
        return false;
      }
    }
    write64(table + ((virtualAddress >> kTableShift) & kIndexMask) * 8,
            ((pages.physical + offset) & kAddressMask) | flags);
  }
  publish();
  return true;
}
} // namespace desktop::amdgpu
