/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: IOMMUs
 *   Desktop Tools
 **********************************************************/
#include "dart.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
uint64_t MemoryBase;
uint64_t MemorySize;

// What an error says: that there is one, and of what kind.
constexpr uint32_t kErrorPending = 1u << 31;
constexpr uint32_t kNoTable = 1u << 0;
constexpr uint32_t kNoRegion = 1u << 1;
constexpr uint32_t kNoPage = 1u << 2;
constexpr uint32_t kErrorWriting = 1u << 3;

constexpr uint32_t kTranslates = 1u << 7;
constexpr uint32_t kTableValid = 1u << 31;
constexpr uint32_t kTableShift = 12;
constexpr uint64_t kValid = 1;

constexpr uint64_t target(uint64_t entry) { return (entry & 0xfffffffc00) << 4; }

uint64_t tableEntry(uint64_t table, uint64_t index) {
  return *static_cast<volatile uint64_t *>(memoryAt(table + index * 8, sizeof(uint64_t)));
}

bool within(uint64_t offset, uint64_t base, uint64_t size) {
  return (offset >= base) && (offset - base < size);
}
} // namespace

void setMemory(uint64_t base, uint64_t size) {
  MemoryBase = base;
  MemorySize = size;
}

void *memoryAt(uint64_t physical, uint64_t size) {
  if (!within(physical, MemoryBase, MemorySize) || (size > MemoryBase + MemorySize - physical)) {
    fail("a device or its IOMMU's tables sent outside memory, to", physical);
  }
  return reinterpret_cast<void *>(physical);
}

// The entry for an address, or what is wrong with it.
uint32_t Dart::find(uint32_t stream, uint64_t address, uint64_t &entry) const {
  constexpr uint64_t kIndex = (1u << kIndexBits) - 1;
  auto page = address >> kPageBits;
  auto root = tables_[stream * kTablesPerStream];
  if (!(enabled_ & (1u << stream)) || !(control_[stream] & kTranslates) || !(root & kTableValid)) {
    return kNoTable;
  }
  if (address >> 32) {
    return kNoRegion;
  }
  auto region =
      tableEntry(uint64_t{root & ~kTableValid} << kTableShift, (page >> kIndexBits) & kIndex);
  if (!(region & kValid)) {
    return kNoRegion;
  }
  entry = tableEntry(target(region), page & kIndex);
  return (entry & kValid) ? 0 : kNoPage;
}

bool Dart::maps(uint32_t stream, uint64_t address) const {
  uint64_t entry = 0;
  return !find(stream, address, entry);
}

bool Dart::translate(uint32_t stream, uint64_t address, uint64_t &physical) {
  auto page = address >> kPageBits;
  auto &cached = cache_[(page + stream) % kCacheSize];
  if (!cached.valid || (cached.page != page) || (cached.stream != stream)) {
    uint64_t entry = 0;
    if (auto error = find(stream, address, entry)) {
      if (!(error_ & kErrorPending)) {
        error_ = kErrorPending | (stream << 24) | kErrorWriting | error;
        errorAddress_ = address;
      }
      setLine(line_, true);
      return false;
    }
    if ((entry & kWholePage) != kWholePage) {
      fail("an IOMMU's entry for less than a page,", entry);
    }
    cached = {page, entry, stream, true};
  }
  physical = target(cached.entry) | (address & (kPageSize - 1));
  return true;
}

void Dart::serve(uint32_t stream, uint64_t root) {
  enabled_ |= 1u << stream;
  control_[stream] = kTranslates;
  tables_[stream * kTablesPerStream] = kTableValid | static_cast<uint32_t>(root >> kTableShift);
}

uint32_t Dart::read(uint64_t offset) const {
  constexpr uint32_t kIsLocked = 1u << 15;
  switch (offset) {
  case 0x20:
    return 0;
  case 0x60:
    return locked_ ? kIsLocked : 0;
  case 0x34:
    return selected_;
  case 0x40:
    return error_;
  case 0x50:
    return static_cast<uint32_t>(errorAddress_);
  case 0x54:
    return static_cast<uint32_t>(errorAddress_ >> 32);
  case 0xfc:
    return enabled_;
  default:
    break;
  }
  if (within(offset, 0x100, sizeof(control_))) {
    return control_[(offset - 0x100) / 4];
  }
  if (within(offset, 0x200, sizeof(tables_))) {
    return tables_[(offset - 0x200) / 4];
  }
  fail("a read of an IOMMU register that is not modeled,", offset);
}

void Dart::write(uint64_t offset, uint32_t value) {
  constexpr uint32_t kForget = 1u << 20;
  if ((offset == 0x20) && (value == kForget)) {
    for (auto &cached : cache_) {
      cached.valid = cached.valid && !(selected_ & (1u << cached.stream));
    }
  } else if (offset == 0x34) {
    selected_ = value;
  } else if (offset == 0x40) {
    error_ &= ~value;
    if (!(error_ & kErrorPending)) {
      setLine(line_, false);
    }
  } else if (locked_) {
    fail("a change to an IOMMU that is locked, at", offset);
  } else if (offset == 0xfc) {
    enabled_ = value;
  } else if (within(offset, 0x100, sizeof(control_))) {
    control_[(offset - 0x100) / 4] = value;
  } else if (within(offset, 0x200, sizeof(tables_))) {
    tables_[(offset - 0x200) / 4] = value;
  } else {
    fail("a write to an IOMMU register that is not modeled,", offset);
  }
}
} // namespace desktop::macmodel
