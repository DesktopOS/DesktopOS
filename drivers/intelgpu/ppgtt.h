/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Per-context page tables
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

// A VM's page tables (PPGTT), as xe_pt builds them for Panther Lake: five levels of 512 entries
// (xe's vm_max_level of 4) over a 48-bit address space (va_bits), so the root uses its first entry
// only, each table a page of system memory the GPU reads by its device address. Kept pure, so
// gt_test.cpp can walk them.
//
// Panther Lake's GPU does not snoop the processor's caches when it walks page tables (xe's
// has_cached_pt is false there), so xe maps them write-combining and names them uncached. The
// driver maps all memory write-back, so each table is written back to memory once changed
// (Pages::flush), a new table before the entry that points at it, and tables are named with
// the uncached PAT index.
//
// A VM made with scratch pages, as Mesa asks for, reads zeros and drops writes wherever nothing is
// bound: its empty entries are NULL entries (XE_PTE_NULL) up to the 1 GiB level, and above it they
// point at shared tables, one a level, whose leaves are NULL 1 GiB entries, as
// xe_vm_create_scratch makes them.
namespace desktop::intel_gpu::ppgtt {

inline constexpr unsigned kLevels = 5;
// The levels whose entries may be leaves: 4 KiB, 2 MiB and 1 GiB (MAX_HUGEPTE_LEVEL is 2).
inline constexpr unsigned kHugeLevels = 2;
inline constexpr unsigned kEntries = 512;
inline constexpr uint64_t kPage = 4096;
inline constexpr unsigned kAddressBits = 48;
inline constexpr uint64_t kAddressLimit = uint64_t{1} << kAddressBits;

// Entry bits (regs/xe_gtt_defs.h).
inline constexpr uint64_t kPresent = 1u << 0;
inline constexpr uint64_t kWritable = 1u << 1;
inline constexpr uint64_t kNull = 1u << 9;
inline constexpr uint64_t kAddressMask = 0x0000fffffffff000;

// The PAT index tables are named with, uncached (XE_CACHE_NONE, which pde_pat_index picks for
// tables the processor maps write-combining); and the one NULL entries carry, write-back
// (XE_CACHE_WB, as __xe_pt_empty_pte gives them), which no memory access uses.
inline constexpr unsigned kTablePat = 3;
inline constexpr unsigned kNullPat = 2;

// A table entry pointing at the next level's table at `address`.
uint64_t pde(uint64_t address);
// A leaf entry at `level` (0 for 4 KiB, 1 for 2 MiB, 2 for 1 GiB) mapping `address` with PAT
// index `pat`, writable unless `readOnly` (xelp_pte_encode_addr).
uint64_t pte(uint64_t address, unsigned pat, unsigned level, bool readOnly = false);
// What an empty entry at `level`, 0 to kHugeLevels, holds: a NULL leaf with scratch pages, nothing
// without.
uint64_t empty(unsigned level, bool scratch);

// The xe3_lpg PAT table's coherence and compression, for what clients may map with.
enum class Coherence { kReserved, kNone, kOneWay, kTwoWay };
Coherence coherence(unsigned pat);
bool compressed(unsigned pat);
// Why a client's mapping with `pat` is refused, or nullptr: indices past the table or reserved,
// and any the GPU does not snoop through, since the processor caches every page it maps write-back
// (xe_vm_bind_ioctl_validate_bo's rule for WB buffers). That leaves one compressed index, 16
// (XE_CACHE_WB_COMPRESSION), whose memory must also allow compression and have had its flat CCS
// cleared, which the caller sees to.
const char *patProblem(unsigned pat);

// The range a selective TLB invalidation covers for [start, end): a power of two of at least
// 4 KiB, aligned to itself, and 16 MiB or more once it reaches 2 MiB
// (normalize_invalidation_range).
struct Range {
  uint64_t start;
  uint64_t length;
};
Range invalidationRange(uint64_t start, uint64_t end);

// A page of a table: where the processor writes its entries and where the GPU reads them.
struct Page {
  uint64_t *entries = nullptr;
  uint64_t address = 0;
};

// Where the tree's pages come from and go back to, and how what it writes reaches memory.
class Pages {
public:
  virtual ~Pages() = default;
  virtual std::optional<Page> allocate() = 0;
  virtual void free(const Page &page) = 0;
  // Writes the page's entries back to memory, where the GPU's walks read them.
  virtual void flush(const Page &page) = 0;
};

class Tree {
public:
  Tree(Pages &pages, bool scratch);
  ~Tree();
  Tree(const Tree &) = delete;
  Tree &operator=(const Tree &) = delete;

  // Whether the root (and with scratch pages the shared table) could be made.
  bool valid() const { return root_ != nullptr; }
  // The root's entry, which a context names as its PDP (xe_vm_pdp4_descriptor).
  uint64_t descriptor() const;
  bool scratch() const { return scratch_; }

  // Points the 4 KiB pages from `address` at `pages`, a device address each, with `pat`. False
  // where a table could not be allocated, after undoing nothing: the entries already written stay.
  bool map(uint64_t address, std::span<const uint64_t> pages, unsigned pat, bool readOnly);
  // Points `size` bytes from `address` at nothing: reads give zeros and writes are dropped
  // (DRM_XE_VM_BIND_FLAG_NULL).
  bool mapNull(uint64_t address, uint64_t size);
  // Empties `size` bytes from `address`. The tables stay until the tree goes.
  void unmap(uint64_t address, uint64_t size);

  // The leaf entry translating `address`, or nothing where no table reaches it.
  std::optional<uint64_t> leaf(uint64_t address) const;
  // How many tables the tree holds, the shared scratch one included.
  size_t tables() const { return tables_; }

private:
  struct Table;
  Table *table(Table &parent, unsigned index, unsigned level);
  template <typename Write> bool walk(uint64_t address, uint64_t size, Write write);
  void release(Table &table);
  uint64_t emptyEntry(unsigned level) const;
  // Writes back each table an operation changed, once.
  void flushTouched();

  Pages &pages_;
  bool scratch_;
  std::unique_ptr<Table> root_;
  std::array<std::unique_ptr<Table>, kLevels> scratchTables_;
  size_t tables_ = 0;
  std::vector<Table *> touched_;
};
} // namespace desktop::intel_gpu::ppgtt
