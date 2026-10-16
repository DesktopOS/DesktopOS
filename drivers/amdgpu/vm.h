/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU page tables
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "heap.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace desktop::amdgpu {

// A process address space's page tables in GMC 9's four-level format, as amdgpu lays them out on
// Raven and Picasso: a root directory (PDB2) over bits 47-39 of the address, directories over bits
// 38-30 (PDB1) and 29-21 (PDB0), and page tables over bits 20-12, each a 4 KB page of 512 64-bit
// entries. A directory entry holds the next table's physical address and its valid bit; a page
// table entry holds a page's physical address and its permissions and memory type (amdgpu_vm.h).
// Tables are pages of the carve-out heap, as the hub reads them by physical address, and go back
// to it when the tables are destroyed. Emptied tables are kept until then.
class PageTables {
public:
  // amdgpu_vm.h's page table entry bits: valid, system (the page is in system memory, not the
  // carve-out), snooped (the GPU's accesses are coherent with the processor's caches), executable,
  // readable and writable, and MTYPE in bits 57-58: 0 is NC, cached without coherence beyond
  // snooping, and 3 is uncached.
  static constexpr uint64_t kValid = 1ull << 0;
  static constexpr uint64_t kSystem = 1ull << 1;
  static constexpr uint64_t kSnooped = 1ull << 2;
  static constexpr uint64_t kExecutable = 1ull << 4;
  static constexpr uint64_t kReadable = 1ull << 5;
  static constexpr uint64_t kWritable = 1ull << 6;
  static constexpr uint64_t kUncached = 3ull << 57;
  // A carve-out page, as this driver maps its own and its clients' frame buffer memory.
  static constexpr uint64_t kReadWrite = kValid | kExecutable | kReadable | kWritable | kUncached;
  // A system memory page, snooped as amdgpu maps cached GTT memory for clients: MTYPE NC.
  static constexpr uint64_t kSystemReadWrite =
      kValid | kSystem | kSnooped | kExecutable | kReadable | kWritable;
  // The same but uncached, as amdgpu's GART maps its own GTT memory (gart_pte_flags).
  static constexpr uint64_t kSystemUncachedReadWrite = kSystemReadWrite | kUncached;
  static constexpr size_t kPageSize = 4096;

  // Takes the root from `heap`, zeroed. valid() is false if the heap had no page.
  explicit PageTables(CarveOutHeap &heap);
  ~PageTables();

  PageTables(const PageTables &) = delete;
  PageTables &operator=(const PageTables &) = delete;

  bool valid() const { return !tables_.empty(); }

  // The root directory's physical address, for the hub's context registers.
  uint64_t root() const { return tables_.front().physical; }

  // Maps `pages`, physically contiguous and page-aligned, at `address` with `flags`, adding
  // directories and tables from the heap as needed. False if an address is unaligned or the heap
  // runs out, in which case earlier pages may be mapped.
  bool map(uint64_t address, const CarveOutRange &pages, uint64_t flags);

  // The same for pages anywhere, one physical address per page in address order.
  bool map(uint64_t address, std::span<const uint64_t> frames, uint64_t flags);

  // Clears the entries for `size` bytes from `address`. Pages never mapped are left alone.
  void unmap(uint64_t address, uint64_t size);

  // The page table entry for `address`, or zero if no table covers it.
  uint64_t lookup(uint64_t address);

  // Pages of the heap used for tables, the root included.
  size_t pagesUsed() const { return tables_.size(); }

private:
  // The page table entry for `address`, adding directories and tables as needed if `add`. Null if
  // the heap is exhausted, or if a table is missing and `add` is false.
  volatile uint8_t *entry(uint64_t address, bool add);

  CarveOutHeap &heap_;
  // Every table taken from the heap, the root first.
  std::vector<CarveOutRange> tables_;
};
} // namespace desktop::amdgpu
