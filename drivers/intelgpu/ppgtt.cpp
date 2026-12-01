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
    break;
  }
  if (compressed(pat)) {
    return "a compressed PAT index, which the driver does not support yet";
  }
  return nullptr;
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
  uint64_t rootEmpty = 0;
  if (scratch_) {
    // xe_vm_create_scratch: one table of NULL 1 GiB entries every empty root entry points at.
    auto scratchPage = pages_.allocate();
    if (!scratchPage) {
      pages_.free(*rootPage);
      --tables_;
      return;
    }
    ++tables_;
    scratchTable_ = std::make_unique<Table>();
    scratchTable_->page = *scratchPage;
    scratchTable_->level = kLevels - 2;
    for (unsigned entry = 0; entry < kEntries; ++entry) {
      scratchPage->entries[entry] = empty(kLevels - 2, true);
    }
    pages_.flush(*scratchPage);
    rootEmpty = pde(scratchPage->address);
  }
  for (unsigned entry = 0; entry < kEntries; ++entry) {
    rootPage->entries[entry] = rootEmpty;
  }
  pages_.flush(*rootPage);
  root_ = std::move(root);
}

Tree::~Tree() {
  if (root_) {
    release(*root_);
  }
  if (scratchTable_) {
    pages_.free(scratchTable_->page);
  }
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

// The table `parent`'s entry `index` points at, made empty and linked in where there was none.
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
  for (unsigned entry = 0; entry < kEntries; ++entry) {
    page->entries[entry] = empty(level, scratch_);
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

template <typename Write> bool Tree::walk(uint64_t address, uint64_t size, Write write) {
  if (!root_ || (address & (kPage - 1)) || (size & (kPage - 1)) || (address >= kAddressLimit) ||
      (size > kAddressLimit - address)) {
    return false;
  }
  Table *last = nullptr;
  for (uint64_t offset = 0; offset < size; offset += kPage) {
    auto at = address + offset;
    auto *table = root_.get();
    for (unsigned level = kLevels - 1; level > 0; --level) {
      table = this->table(*table, index(at, level), level - 1);
      if (!table) {
        flushTouched();
        return false;
      }
    }
    write(table->page.entries[index(at, 0)], offset / kPage);
    if (table != last) {
      touched_.push_back(table);
      last = table;
    }
  }
  flushTouched();
  return true;
}

bool Tree::map(uint64_t address, std::span<const uint64_t> pages, unsigned pat, bool readOnly) {
  return walk(address, pages.size() * kPage,
              [&](uint64_t &entry, uint64_t page) { entry = pte(pages[page], pat, 0, readOnly); });
}

bool Tree::mapNull(uint64_t address, uint64_t size) {
  return walk(address, size,
              [](uint64_t &entry, uint64_t) { entry = pte(0, kNullPat, 0) | kNull; });
}

void Tree::unmap(uint64_t address, uint64_t size) {
  if (!root_) {
    return;
  }
  for (uint64_t offset = 0; offset < size; offset += kPage) {
    auto at = address + offset;
    const Table *table = root_.get();
    for (unsigned level = kLevels - 1; table && (level > 0); --level) {
      table = (*table->children)[index(at, level)].get();
    }
    if (table) {
      table->page.entries[index(at, 0)] = empty(0, scratch_);
      touched_.push_back(const_cast<Table *>(table));
    }
  }
  flushTouched();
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
      if ((level == kLevels - 1) && scratchTable_) {
        return scratchTable_->page.entries[index(address, level - 1)];
      }
      return entry;
    }
    table = child;
  }
}
} // namespace desktop::intel_gpu::ppgtt
