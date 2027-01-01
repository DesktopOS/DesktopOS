/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   IOMMU translations
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/device.h>
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>
#include <kernel/range_allocator.h>
#include <kernel/spinlock.h>

// The part of IOMMU support that does not depend on the kind of unit. Each PCI requester a unit
// sees gets a translation of its own the first time a Device names it: page tables the unit walks,
// kept by the unit's driver, an allocator for the device addresses entered there and, where the
// unit remaps interrupts, entries for the message interrupts the device may raise. Translations
// last until the machine stops, shared by every Device made for their requester. See
// kernel/iommu.md.
namespace desktop::kernel::iommu {

// One requester's page tables, kept by its unit's driver.
class Tables {
public:
  virtual ~Tables() = default;

  // Enters `count` pages, frame `frames[i]` at device address `address + i * kPageSize`, readable
  // and writable by the device, and makes the entries visible to the unit before returning. The
  // addresses are free. `address` and `count` are whole numbers of the unit's pages (pageSize), and
  // the frames of each of those are one run aligned to its size, as in unmap. Throws
  // OutOfMemoryException if a table cannot be allocated; entries made before that stay, and the
  // caller removes them.
  virtual void map(uint64_t address, const physaddr_t *frames, size_t count) = 0;

  // Removes the entries for `count` pages from `address`, then invalidates whatever the unit has
  // cached for them and waits for it to confirm, so the pages may be freed once this returns.
  // Entries that are absent are skipped. Does not throw.
  virtual void unmap(uint64_t address, size_t count) = 0;

  // Whether the unit remaps the requester's message interrupts: takes each from an entry only the
  // requester may name, so the device raises only the interrupts entered for it.
  virtual bool remapsInterrupts() const { return false; }

  // Enters for the requester the message interrupt the processors' interrupt controller
  // takes as `address` and `data`, makes the entry visible to the unit, and replaces `address` and
  // `data` with what the device writes to raise it through the entry. Returns the entry, for
  // removeInterrupt. Called only when remapsInterrupts(). Throws OutOfMemoryException if no
  // entry is free, and InvalidParameterException for a message the unit cannot remap.
  virtual unsigned enterInterrupt(uint64_t &, uint32_t &) { throw NotImplementedException(); }

  // Removes an entry enterInterrupt made, then waits for the unit to confirm it no longer uses it,
  // so the interrupt can go to another device once this returns. Does not throw.
  virtual void removeInterrupt(unsigned) {}
};

// One IOMMU, as its driver presents it.
class Unit {
public:
  virtual ~Unit() = default;

  // The size of the pages the unit maps: kPageSize, or a power of two of them, at most 2 MB. A
  // Device's memory comes in whole ones, so its translation reaches no one else's.
  virtual size_t pageSize() const { return kPageSize; }

  // Gives the device addresses allocations may have, as physicalRanges gives RAM's, whose own they
  // are unless the unit cannot translate those. RAM's never name device registers, a peer's BAR or
  // the interrupt window, and a unit that gives others has to leave out what a write to one of them
  // would reach in place of memory.
  virtual size_t deviceAddresses(PhysicalRange *ranges, size_t capacity) const {
    return physicalRanges(ranges, capacity);
  }

  // Whether `requester`, in DeviceDescription's encoding, reaches memory through this unit.
  virtual bool covers(uint32_t requester) const = 0;

  // The requester that stands for a device that is no PCI function, by the address of its first
  // registers, or kNoRequester if this unit is not in front of it. It is none a function can have:
  // its segment is kDeviceSegment.
  static constexpr uint32_t kDeviceSegment = 0xffff;
  virtual uint32_t requesterAt(physaddr_t) const { return kNoRequester; }

  // The requester the unit sees in place of `requester`, one it covers: itself, unless firmware
  // says the unit sees it as another, as for a function behind a bridge to a conventional bus.
  // Requesters seen as one share its translation.
  virtual uint32_t seenAs(uint32_t requester) const { return requester; }

  // Whether the kernel keeps `requester`, one the unit covers, for itself, so that no Device may
  // be made for it: one that raises the kernel's own interrupts, such as an AMD-Vi unit's own
  // function or the requester an I/O APIC presents.
  virtual bool keeps(uint32_t) const { return false; }

  // Creates the tables for a requester seenAs returns, with nothing in them but what the unit
  // itself needs (an interrupt doorbell), and points the unit's entries for it, and for every
  // requester it sees as it, at them. Called once per requester, the first time a Device names it
  // or one seen as it. Throws OutOfMemoryException.
  virtual Tables *attach(uint32_t requester) = 0;

  // Programs the unit again after the machine woke from suspend, which lost its registers but not
  // its tables, and discards what it cached. Called before any device resumes.
  virtual void resume() {}

  // Each run of the unit's registers, which no process may map: whoever could write them could turn
  // translation off.
  virtual size_t registerRuns() const { return 1; }
  virtual PhysicalRange registers(size_t run) const = 0;
};

// Gives the device addresses below `end` outside the `count` ranges of `taken`, as
// Unit::deviceAddresses does, for a unit whose addresses are not RAM's. Sorts `taken`.
size_t addressesOutside(PhysicalRange *taken, size_t count, uint64_t end, PhysicalRange *ranges,
                        size_t capacity);

// Makes `unit` translate the requesters it covers. Its driver calls this once the unit is on, with
// every requester blocked, before the first user process; the unit is never removed.
void addUnit(Unit &unit);

// Whether any byte of [address, address + size) is a unit's registers.
bool containsUnitRegisters(physaddr_t address, size_t size);

// Resumes every unit; see Unit::resume.
void resume();

// One requester's translation.
class Translation {
public:
  // Sets up the address allocator. The tables come from the unit afterwards, since building them
  // is what points the unit at them; see translation().
  Translation(uint32_t requester, const Unit &unit);

  // The requester its unit sees, which may stand for several; see Unit::seenAs.
  uint32_t requester() const { return requester_; }

  // The size of the pages its unit maps; see Unit::pageSize.
  size_t pageSize() const { return pageSize_; }

  // Allocates `count` pages of device addresses at a multiple of `alignment`, a power of two, with
  // the last byte below `limit`, enters `frames` there and returns the first address. `count` and
  // `frames` are in whole pages of pageSize(); see Tables::map. Addresses come from the ranges the
  // unit gives (Unit::deviceAddresses), lowest first, above the first megabyte. Throws
  // OutOfMemoryException if no run of addresses or no table can be had.
  uint64_t map(const physaddr_t *frames, size_t count, uint64_t limit, size_t alignment);

  // Removes what map() entered at `address` for `count` pages, waits for the unit to stop using
  // it, and frees the addresses. Does not throw.
  void unmap(uint64_t address, size_t count);

  // Interrupt remapping, where the unit does it for this requester; see Tables::remapsInterrupts.
  bool remapsInterrupts() const { return tables_->remapsInterrupts(); }
  unsigned enterInterrupt(uint64_t &address, uint32_t &data) {
    return tables_->enterInterrupt(address, data);
  }
  void removeInterrupt(unsigned entry) { tables_->removeInterrupt(entry); }

  // Accesses the unit refused for this requester, as its driver reports them.
  uint64_t faults() const { return faults_.load(std::memory_order_relaxed); }
  void countFault() { faults_.fetch_add(1, std::memory_order_relaxed); }

private:
  // A span's payload: kHole for addresses outside the unit's ranges, otherwise the first address of
  // the allocation, so neighbouring allocations never merge and each is released whole, which needs
  // no node.
  static constexpr uint64_t kHole = 1;

  friend Translation *translation(uint32_t requester);

  const uint32_t requester_;
  const size_t pageSize_;
  Tables *tables_ = nullptr;
  RangeAllocator<uint64_t> addresses_;
  Spinlock lock_{"iommu translation"};
  std::atomic<uint64_t> faults_{0};
};

// The translation for `requester`, created the first time it or a requester its unit sees as the
// same is asked for; null if no unit covers the requester. Throws AccessDeniedException for a
// requester its unit keeps (Unit::keeps), and OutOfMemoryException if it cannot be created.
Translation *translation(uint32_t requester);

// The same for a device that is no PCI function, by the address of its first registers.
Translation *translationAt(physaddr_t registers);

// The translation for the requester a unit sees, `requester`, if one exists, without creating it,
// for a unit's driver reporting a fault. Callable at dispatch level.
Translation *existingTranslation(uint32_t requester);
} // namespace desktop::kernel::iommu
