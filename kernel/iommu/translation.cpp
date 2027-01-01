/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   IOMMU translations
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <memory>
#include <vector>

namespace desktop::kernel::iommu {
namespace {

// More units than any machine here has.
constexpr size_t kMaxUnits = 16;

// The first megabyte is never a device address: on a PC it holds the firmware's legacy regions,
// and leaving it out costs nothing anywhere.
constexpr uint64_t kFirstAddress = 0x100000;

// Units are added at boot, before any process can create a Device, and never removed, so readers
// take the count with acquire and read the array without a lock.
Unit *Units[kMaxUnits];
std::atomic<size_t> UnitCount{0};

// Translations by requester, never removed. Looked up when a Device is created and when a fault is
// reported, both rare.
std::vector<Translation *> Translations;
Spinlock TranslationsLock{"iommu translations"};

Unit *unitFor(uint32_t requester) {
  auto count = UnitCount.load(std::memory_order_acquire);
  for (size_t i = 0; i < count; ++i) {
    if (Units[i]->covers(requester)) {
      return Units[i];
    }
  }

  return nullptr;
}

Translation *find(uint32_t requester) {
  auto found = std::lower_bound(Translations.begin(), Translations.end(), requester,
                                [](const Translation *translation, uint32_t wanted) {
                                  return translation->requester() < wanted;
                                });
  return ((found != Translations.end()) && ((*found)->requester() == requester)) ? *found : nullptr;
}
} // namespace

size_t addressesOutside(PhysicalRange *taken, size_t count, uint64_t end, PhysicalRange *ranges,
                        size_t capacity) {
  std::sort(taken, taken + count,
            [](const PhysicalRange &a, const PhysicalRange &b) { return a.start < b.start; });

  size_t given = 0;
  uint64_t at = 0;
  auto add = [&](uint64_t to) {
    if ((to > at) && (given < capacity)) {
      ranges[given++] = {at, to - at};
    }
  };
  for (size_t i = 0; i < count; ++i) {
    add(std::min<uint64_t>(taken[i].start, end));
    at = std::max<uint64_t>(at, taken[i].start + taken[i].size);
  }
  add(end);
  return given;
}

void addUnit(Unit &unit) {
  auto count = UnitCount.load(std::memory_order_relaxed);
  if (count == kMaxUnits) {
    panic("More IOMMUs than the kernel keeps");
  }

  Units[count] = &unit;
  UnitCount.store(count + 1, std::memory_order_release);
}

void resume() {
  auto count = UnitCount.load(std::memory_order_acquire);
  for (size_t i = 0; i < count; ++i) {
    Units[i]->resume();
  }
}

bool containsUnitRegisters(physaddr_t address, size_t size) {
  // A range that wraps reaches everything above its start.
  auto last = (size && (address + size - 1 >= address)) ? address + size - 1 : ~physaddr_t{0};
  auto count = UnitCount.load(std::memory_order_acquire);
  for (size_t i = 0; i < count; ++i) {
    for (size_t run = 0; run < Units[i]->registerRuns(); ++run) {
      auto registers = Units[i]->registers(run);
      if ((address < registers.start + registers.size) && (last >= registers.start)) {
        return true;
      }
    }
  }

  return false;
}

Translation::Translation(uint32_t requester, const Unit &unit)
    : requester_(requester), pageSize_(unit.pageSize()) {
  // Everything between and below the unit's ranges is a hole.
  PhysicalRange ranges[64];
  auto count = std::min(unit.deviceAddresses(ranges, std::size(ranges)), std::size(ranges));
  std::sort(ranges, ranges + count,
            [](const PhysicalRange &a, const PhysicalRange &b) { return a.start < b.start; });

  uint64_t top = kFirstAddress;
  for (size_t i = 0; i < count; ++i) {
    top = std::max(top, ranges[i].start + ranges[i].size);
  }

  addresses_.reset(kFirstAddress, top);
  auto covered = kFirstAddress;
  for (size_t i = 0; i < count; ++i) {
    auto start = std::max(ranges[i].start, kFirstAddress);
    if (start > covered) {
      addresses_.allocateAt(covered, start - covered, kHole);
    }

    covered = std::max(covered, ranges[i].start + ranges[i].size);
  }
}

uint64_t Translation::map(const physaddr_t *frames, size_t count, uint64_t limit,
                          size_t alignment) {
  auto size = count * kPageSize;
  Spinlock::Region lock(lock_);

  auto ceiling = std::min<uint64_t>(limit, addresses_.limit());
  auto address =
      addresses_.findFree(size, 0, std::max(alignment, pageSize_), kFirstAddress, ceiling);
  if (!address || !addresses_.allocateAt(address, size, address)) {
    throw OutOfMemoryException();
  }

  try {
    tables_->map(address, frames, count);
  } catch (...) {
    tables_->unmap(address, count);
    addresses_.release(address, size);
    throw;
  }

  return address;
}

void Translation::unmap(uint64_t address, size_t count) {
  Spinlock::Region lock(lock_);
  tables_->unmap(address, count);

  // The span is exactly the allocation, so releasing it splits nothing and allocates nothing.
  addresses_.release(address, count * kPageSize);
}

Translation *translation(uint32_t requester) {
  auto unit = unitFor(requester);
  if (!unit) {
    return nullptr;
  }

  if (unit->keeps(requester) || unit->keeps(unit->seenAs(requester))) {
    throw AccessDeniedException();
  }

  requester = unit->seenAs(requester);
  Spinlock::Region lock(TranslationsLock);
  if (auto existing = find(requester)) {
    return existing;
  }

  // Everything that can fail comes before the unit is pointed at the new tables, since that cannot
  // be undone: the vector's room, then the translation's own allocator.
  Translations.reserve(Translations.size() + 1);
  std::unique_ptr<Translation> created(new Translation(requester, *unit));
  created->tables_ = unit->attach(requester);
  Translations.insert(std::upper_bound(Translations.begin(), Translations.end(), requester,
                                       [](uint32_t wanted, const Translation *translation) {
                                         return wanted < translation->requester();
                                       }),
                      created.get());
  return created.release();
}

Translation *translationAt(physaddr_t registers) {
  auto count = UnitCount.load(std::memory_order_acquire);
  for (size_t i = 0; registers && (i < count); ++i) {
    if (auto requester = Units[i]->requesterAt(registers); requester != kNoRequester) {
      return translation(requester);
    }
  }
  return nullptr;
}

Translation *existingTranslation(uint32_t requester) {
  Spinlock::Region lock(TranslationsLock);
  return find(requester);
}
} // namespace desktop::kernel::iommu
