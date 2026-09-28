/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU page tables
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"

#include <cstddef>
#include <cstdint>

namespace desktop::amdgpu {

// A process address space's page tables in GMC 9's four-level format, as amdgpu lays them out on
// Raven and Picasso: a root directory (PDB2) over bits 47-39 of the address, directories over bits
// 38-30 (PDB1) and 29-21 (PDB0), and page tables over bits 20-12, each a 4 KiB page of 512 64-bit
// entries. A directory entry holds the next table's physical address and its valid bit; a page
// table entry holds a page's physical address and its permissions and memory type (amdgpu_vm.h).
// Tables come from a pool in the carve-out, as the hub reads them by physical address.
class PageTables {
public:
  // amdgpu_vm.h's page table entry bits: valid, readable, writable and executable, and MTYPE in
  // bits 57-58, 3 being uncached. A page in the carve-out is local memory, so the system bit is
  // clear.
  static constexpr uint64_t kValid = 1ull << 0;
  static constexpr uint64_t kExecutable = 1ull << 4;
  static constexpr uint64_t kReadable = 1ull << 5;
  static constexpr uint64_t kWritable = 1ull << 6;
  static constexpr uint64_t kUncached = 3ull << 57;
  static constexpr uint64_t kReadWrite = kValid | kExecutable | kReadable | kWritable | kUncached;
  static constexpr size_t kPageSize = 4096;

  // Zeroes the pool's first page, which becomes the root.
  explicit PageTables(const CarveOutRange &pool);

  // The root directory's physical address, for the hub's context registers.
  uint64_t root() const { return pool_.physical; }

  // Maps `pages`, physically contiguous and page-aligned, at `address` with `flags`, adding
  // directories and tables from the pool as needed. False if an address is unaligned or the pool
  // runs out, in which case earlier pages may be mapped.
  bool map(uint64_t address, const CarveOutRange &pages, uint64_t flags);

  // Pages of the pool in use, the root included.
  size_t pagesUsed() const { return used_ / kPageSize; }

private:
  // The table a directory entry points to, adding one if the entry is not valid. Null if the pool
  // is exhausted.
  volatile uint8_t *next(volatile uint8_t *entry);

  CarveOutRange pool_;
  size_t used_ = 0;
};
} // namespace desktop::amdgpu
