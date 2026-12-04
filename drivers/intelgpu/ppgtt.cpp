/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Per-context page tables
 *   Desktop Drivers
 **********************************************************/
#include "ppgtt.h"

#include "gt_registers.h"

#include <algorithm>
#include <bit>

namespace desktop::intel_gpu::ppgtt {
namespace {
constexpr uint64_t kPat0 = uint64_t{1} << 3;
constexpr uint64_t kPat1 = uint64_t{1} << 4;
constexpr uint64_t kPat2Leaf = uint64_t{1} << 7;
constexpr uint64_t kPat2Directory = uint64_t{1} << 12;
constexpr uint64_t kPat3 = uint64_t{1} << 62;
constexpr uint64_t kPat4 = uint64_t{1} << 61;
constexpr uint64_t kPageSize2M = uint64_t{1} << 7; // XE_PDE_PS_2M, and XE_PDPE_PS_1G one up

// The PAT register fields xe2_pat_table's entries set.
constexpr uint32_t kPatCompression = 1u << 9; // XE2_COMP_EN
constexpr uint32_t kPatCoherence = 0x3;       // XE2_COH_MODE

constexpr unsigned shift(unsigned level) { return 12 + 9 * level; }
constexpr unsigned index(uint64_t address, unsigned level) {
  return static_cast<unsigned>((address >> shift(level)) & (kEntries - 1));
}

// The PAT index a leaf at `level` names.
unsigned patOf(uint64_t leaf, unsigned level) {
  return ((leaf & kPat0) ? 1 : 0) | ((leaf & kPat1) ? 2 : 0) |
         ((leaf & (level ? kPat2Directory : kPat2Leaf)) ? 4 : 0) | ((leaf & kPat3) ? 8 : 0) |
         ((leaf & kPat4) ? 16 : 0);
}

// Entry `which` of the table a leaf at `level` splits into: a leaf a level down with the same PAT
// index and access, mapping its part of the same memory, or nothing where the leaf is NULL. A 2 MiB
// page's 4 KiB pieces run on from 64 KiB-aligned addresses, so they carry the hint.
uint64_t splitEntry(uint64_t leaf, unsigned level, unsigned which) {
  auto pat = patOf(leaf, level);
  bool readOnly = !(leaf & kWritable);
  if (leaf & kNull) {
    return pte(0, pat, level - 1, readOnly) | kNull;
  }
  auto address = (leaf & kAddressMask & ~(span(level) - 1)) + which * span(level - 1);
  auto entry = pte(address, pat, level - 1, readOnly);
  return (level == 1) ? (entry | kHint64K) : entry;
}
} // namespace

struct Tree::Table {
  Page page;
  unsigned level = 0;
  std::unique_ptr<std::array<std::unique_ptr<Table>, kEntries>> children;
};

uint64_t pde(uint64_t address) {
  return (address & kAddressMask) | kPresent | kWritable | kPat0 | kPat1; // kTablePat's two bits
}

uint64_t pte(uint64_t address, unsigned pat, unsigned level, bool readOnly) {
  uint64_t entry = (address & kAddressMask) | kPresent | (readOnly ? 0 : kWritable);
  if (pat & 1) {
    entry |= kPat0;
  }
  if (pat & 2) {
    entry |= kPat1;
  }
  if (pat & 4) {
    entry |= level ? kPat2Directory : kPat2Leaf;
  }
  if (pat & 8) {
    entry |= kPat3;
  }
  if (pat & 16) {
    entry |= kPat4;
  }
  if ((level == 1) || (level == 2)) {
    entry |= kPageSize2M;
  }
  return entry;
}

uint64_t empty(unsigned level, bool scratch) {
  return scratch ? pte(0, kNullPat, level) | kNull : 0;
}

Coherence coherence(unsigned pat) {
  if ((pat >= gt::kPat.size()) || ((pat >= 17) && (pat <= 19))) {
    return Coherence::kReserved;
  }
  switch (gt::kPat[pat] & kPatCoherence) {
  case 2:
    return Coherence::kOneWay;
  case 3:
    return Coherence::kTwoWay;
  default:
    return Coherence::kNone;
  }
}

bool compressed(unsigned pat) {
  return (pat < gt::kPat.size()) && (gt::kPat[pat] & kPatCompression);
}

const char *patProblem(unsigned pat) {
  switch (coherence(pat)) {
  case Coherence::kReserved:
    return "a PAT index the hardware reserves";
  case Coherence::kNone:
    return "a PAT index the GPU does not snoop through, for memory the processor caches";
  default:
    return nullptr;
  }
}

Range invalidationRange(uint64_t start, uint64_t end) {
  constexpr uint64_t k4K = 4096;
  constexpr uint64_t k2M = uint64_t{2} << 20;
  constexpr uint64_t k16M = uint64_t{16} << 20;
  auto original = start;
  auto length = end - start;
  if (length < k4K) {
    length = k4K;
  }
  auto align = std::bit_ceil(length);
  start = start & ~(align - 1);
  end = (end + align - 1) & ~(align - 1);
  length = align;
  while (start + length < end) {
    length <<= 1;
    start = original & ~(length - 1);
  }
  if (length >= k2M) {
    length = std::max(k16M, length);
    start = original & ~(length - 1);
  }
  return {start, length};
}

Tree::Tree(Pages &pages, bool scratch) : pages_(pages), scratch_(scratch) {
  auto rootPage = pages_.allocate();
  if (!rootPage) {
    return;
  }
  ++tables_;
  auto root = std::make_unique<Table>();
  root->page = *rootPage;
  root->level = kLevels - 1;
  root->children = std::make_unique<std::array<std::unique_ptr<Table>, kEntries>>();
  if (scratch_) {
    // xe_vm_create_scratch: a shared table for each level from the 1 GiB one up to below the
    // root, the lowest of NULL 1 GiB entries and each above pointing at the one below.
    for (unsigned level = kHugeLevels; level < kLevels - 1; ++level) {
      auto page = pages_.allocate();
      if (!page) {
        for (auto &table : scratchTables_) {
          if (table) {
            pages_.free(table->page);
            table.reset();
          }
        }
        pages_.free(*rootPage);
        tables_ = 0;
        return;
      }
      ++tables_;
      auto &table = scratchTables_[level];
      table = std::make_unique<Table>();
      table->page = *page;
      table->level = level;
      for (unsigned entry = 0; entry < kEntries; ++entry) {
        page->entries[entry] = emptyEntry(level);
      }
      pages_.flush(*page);
    }
  }
  for (unsigned entry = 0; entry < kEntries; ++entry) {
    rootPage->entries[entry] = emptyEntry(kLevels - 1);
  }
  pages_.flush(*rootPage);
  root_ = std::move(root);
}

Tree::~Tree() {
  if (root_) {
    release(*root_);
  }
  for (auto &table : scratchTables_) {
    if (table) {
      pages_.free(table->page);
    }
  }
}

// __xe_pt_empty_pte: nothing without scratch pages; with them, a NULL leaf up to the 1 GiB level
// and above it the next level's shared scratch table.
uint64_t Tree::emptyEntry(unsigned level) const {
  if (!scratch_ || (level < kHugeLevels + 1)) {
    return empty(level, scratch_);
  }
  return pde(scratchTables_[level - 1]->page.address);
}

void Tree::release(Table &table) {
  if (table.children) {
    for (auto &child : *table.children) {
      if (child) {
        release(*child);
      }
    }
  }
  pages_.free(table.page);
}

uint64_t Tree::descriptor() const { return root_ ? pde(root_->page.address) : 0; }

bool Tree::isLeaf(uint64_t entry, unsigned level) const {
  return (level <= kHugeLevels) && (entry & kPresent) && (entry != emptyEntry(level));
}

Tree::Table *Tree::table(Table &parent, unsigned index, unsigned level) {
  auto &child = (*parent.children)[index];
  if (child) {
    return child.get();
  }
  auto page = pages_.allocate();
  if (!page) {
    return nullptr;
  }
  ++tables_;
  child = std::make_unique<Table>();
  child->page = *page;
  child->level = level;
  if (level) {
    child->children = std::make_unique<std::array<std::unique_ptr<Table>, kEntries>>();
  }
  auto entry = parent.page.entries[index];
  auto split = isLeaf(entry, level + 1);
  for (unsigned which = 0; which < kEntries; ++which) {
    page->entries[which] = split ? splitEntry(entry, level + 1, which) : emptyEntry(level);
  }
  // The new table in memory before the entry pointing at it.
  pages_.flush(*page);
  parent.page.entries[index] = pde(page->address);
  touched_.push_back(&parent);
  return child.get();
}

void Tree::flushTouched() {
  std::sort(touched_.begin(), touched_.end());
  touched_.erase(std::unique(touched_.begin(), touched_.end()), touched_.end());
  for (auto *table : touched_) {
    pages_.flush(table->page);
  }
  touched_.clear();
}

bool Tree::inRange(uint64_t address, uint64_t size) const {
  return root_ && !(address & (kPage - 1)) && !(size & (kPage - 1)) && (address < kAddressLimit) &&
         (size <= kAddressLimit - address);
}

template <typename Leaf> bool Tree::place(uint64_t address, uint64_t size, Leaf leaf) {
  Table *last = nullptr;
  for (uint64_t offset = 0; offset < size;) {
    auto *table = root_.get();
    for (unsigned level = kLevels - 1;; --level) {
      auto slot = index(address + offset, level);
      if ((level <= kHugeLevels) && !(level && (*table->children)[slot])) {
        if (auto entry = leaf(offset, level)) {
          table->page.entries[slot] = *entry;
          if (table != last) {
            touched_.push_back(table);
            last = table;
          }
          offset += span(level);
          break;
        }
      }
      table = this->table(*table, slot, level - 1);
      if (!table) {
        return false;
      }
    }
  }
  return true;
}

void Tree::breakHint(uint64_t address) {
  if (!(address & (kRun - 1)) || (address >= kAddressLimit)) {
    return;
  }
  auto *table = root_.get();
  for (unsigned level = kLevels - 1; level > 0; --level) {
    table = (*table->children)[index(address, level)].get();
    if (!table) {
      return;
    }
  }
  auto first = index(address & ~(kRun - 1), 0);
  for (auto which = first; which < first + kRun / kPage; ++which) {
    table->page.entries[which] &= ~kHint64K;
  }
  touched_.push_back(table);
}

bool Tree::map(uint64_t address, std::span<const uint64_t> pages, unsigned pat, bool readOnly) {
  auto size = pages.size() * kPage;
  if (!inRange(address, size)) {
    return false;
  }
  auto end = address + size;
  // Whether `count` pages from the `first` run on from an address aligned to their size.
  auto runs = [&](uint64_t first, uint64_t count) {
    if (pages[first] & (count * kPage - 1)) {
      return false;
    }
    for (uint64_t page = 1; page < count; ++page) {
      if (pages[first + page] != pages[first] + page * kPage) {
        return false;
      }
    }
    return true;
  };
  // The 64 KiB run last looked at, and whether its entries carry the hint.
  uint64_t run = ~uint64_t{0};
  bool hinted = false;
  auto placed =
      place(address, size, [&](uint64_t offset, unsigned level) -> std::optional<uint64_t> {
        auto at = address + offset;
        auto first = offset / kPage;
        if (level) {
          auto bytes = span(level);
          if ((at & (bytes - 1)) || (size - offset < bytes) || !runs(first, bytes / kPage)) {
            return std::nullopt;
          }
          return pte(pages[first], pat, level, readOnly);
        }
        if ((at & ~(kRun - 1)) != run) {
          run = at & ~(kRun - 1);
          hinted = (run >= address) && (end - run >= kRun) &&
                   runs((run - address) / kPage, kRun / kPage);
        }
        return pte(pages[first], pat, 0, readOnly) | (hinted ? kHint64K : 0);
      });
  breakHint(address);
  breakHint(end);
  flushTouched();
  return placed;
}

bool Tree::mapNull(uint64_t address, uint64_t size) {
  if (!inRange(address, size)) {
    return false;
  }
  auto placed =
      place(address, size, [&](uint64_t offset, unsigned level) -> std::optional<uint64_t> {
        auto bytes = span(level);
        if (((address + offset) & (bytes - 1)) || (size - offset < bytes)) {
          return std::nullopt;
        }
        return pte(0, kNullPat, level) | kNull;
      });
  breakHint(address);
  breakHint(address + size);
  flushTouched();
  return placed;
}

bool Tree::clear(Table &table, uint64_t base, uint64_t start, uint64_t end, Unmapped &unmapped) {
  auto level = table.level;
  auto bytes = span(level);
  bool changed = false;
  for (auto at = start; at < end;) {
    auto slot = index(at, level);
    auto slotStart = base + slot * bytes;
    auto slotEnd = slotStart + bytes;
    auto stop = std::min(end, slotEnd);
    auto &entry = table.page.entries[slot];
    Table *child = level ? (*table.children)[slot].get() : nullptr;
    if (!child && isLeaf(entry, level) && ((at != slotStart) || (stop != slotEnd))) {
      // A larger page the range covers part of, split; the GPU may hold a translation of it whole.
      unmapped.start = std::min(unmapped.start, slotStart);
      unmapped.end = std::max(unmapped.end, slotEnd);
      child = this->table(table, slot, level - 1);
      if (!child) {
        unmapped.split = false;
      }
    }
    if (child) {
      if (clear(*child, slotStart, at, stop, unmapped)) {
        // Left empty: out of the tree, its page the caller's to free.
        entry = emptyEntry(level);
        changed = true;
        unmapped.retired.push_back(child->page);
        std::erase(touched_, child);
        (*table.children)[slot].reset();
        --tables_;
      }
    } else if (entry != emptyEntry(level)) {
      entry = emptyEntry(level);
      changed = true;
    }
    at = stop;
  }
  if (changed) {
    touched_.push_back(&table);
  }
  auto empty = emptyEntry(level);
  return std::all_of(table.page.entries, table.page.entries + kEntries,
                     [empty](uint64_t entry) { return entry == empty; });
}

Tree::Unmapped Tree::unmap(uint64_t address, uint64_t size) {
  Unmapped unmapped{.start = address, .end = address + size};
  if (!inRange(address, size) || !size) {
    return unmapped;
  }
  clear(*root_, 0, address, address + size, unmapped);
  for (auto edge : {address, address + size}) {
    if (edge & (kRun - 1)) {
      breakHint(edge);
      unmapped.start = std::min(unmapped.start, edge & ~(kRun - 1));
      unmapped.end = std::max(unmapped.end, (edge & ~(kRun - 1)) + kRun);
    }
  }
  flushTouched();
  return unmapped;
}

std::optional<uint64_t> Tree::leaf(uint64_t address) const {
  if (!root_ || (address >= kAddressLimit)) {
    return std::nullopt;
  }
  const Table *table = root_.get();
  for (unsigned level = kLevels - 1;; --level) {
    auto entry = table->page.entries[index(address, level)];
    if (level == 0) {
      return entry;
    }
    const Table *child = (*table->children)[index(address, level)].get();
    if (!child) {
      // Above the 1 GiB level an empty entry points at the scratch tables, whose leaves are all
      // the NULL 1 GiB entry.
      return (scratch_ && (level > kHugeLevels)) ? empty(kHugeLevels, true) : entry;
    }
    table = child;
  }
}
} // namespace desktop::intel_gpu::ppgtt
