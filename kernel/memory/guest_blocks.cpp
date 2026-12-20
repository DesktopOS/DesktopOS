/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Blocks in a guest's page tables
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <kernel/guest_blocks.h>
#include <kernel/runtime.h>
#include <kernel/user_walk.h>

namespace desktop::kernel {
namespace {
// The level a block's entry is at, as user_walk.h numbers them.
constexpr int kBlockLevel = 2;
static_assert(levelSpan(kBlockLevel) == kMediumPageSize);

Pte *tableAt(physaddr_t physical) { return static_cast<Pte *>(physicalAddressToVirtual(physical)); }

// The level 2 entry covering `address`, or null if a table above it is missing. `missing` is then
// the level of the entry that has none.
Pte *blockEntry(const UserTables &tables, uintptr_t address, int &missing) {
  auto *table = tableAt(tables.root);
  for (int level = 4;; --level) {
    auto *entry = &table[(address / levelSpan(level)) % 512];
    if (level == kBlockLevel) {
      return entry;
    }
    if (!entry->table()) {
      missing = level;
      return nullptr;
    }
    table = tableAt(entry->physicalAddress());
  }
}

// Invalidates what processors hold of the blocks whose entries were just cleared, the last at
// `address`, and says what went.
PageRelease invalidateBlocks(UserTables &tables, uintptr_t address, size_t blocks) {
  if (!blocks) {
    return {};
  }

  // Any address in a block finds its translation. More than one take everything.
  invalidateUserTlb(tables, (blocks == 1) ? reinterpret_cast<void *>(address) : nullptr);
  PageRelease released = {};
  released.pages = blocks * kBlockPages;
  return released;
}
} // namespace

Pte *findGuestBlock(const UserTables &tables, uintptr_t address) {
  assert(tables.guest);
  int missing;
  auto *entry = blockEntry(tables, address, missing);
  return (entry && entry->present() && !entry->table()) ? entry : nullptr;
}

PageRelease unmapBlockPages(UserTables &tables, uintptr_t address) {
  assert(tables.guest && !(address % kMediumPageSize));
  int missing;
  auto *entry = blockEntry(tables, address, missing);
  if (!entry || !entry->table()) {
    return {};
  }

  // Every entry is a page of a pageset's, which nothing here frees.
  PageRelease released = {};
  auto below = entry->physicalAddress();
  auto *pages = tableAt(below);
  for (size_t i = 0; i < kBlockPages; ++i) {
    released.pages += pages[i].present() ? 1 : 0;
  }

  // The table goes once no processor can still walk it, as in freeUserTables.
  entry->update(Pte(Pte::Type::kInvalid));
  invalidateUserTlb(tables);
  freePage(below);
  released.tables = 1;
  return released;
}

PageRelease dropGuestBlocks(UserTables &tables, uintptr_t address, size_t size) {
  assert(tables.guest);
  size_t dropped = 0;
  uintptr_t last = 0;
  auto end = address + size;
  for (auto at = address & ~(uintptr_t{kMediumPageSize} - 1); at < end;) {
    int missing;
    auto *entry = blockEntry(tables, at, missing);
    if (!entry) {
      // Past everything the missing table would cover.
      at = alignUp(at + 1, levelSpan(missing));
      continue;
    }

    if (entry->present() && !entry->table()) {
      entry->update(Pte(Pte::Type::kInvalid));
      last = at;
      ++dropped;
    }
    at += kMediumPageSize;
  }
  return invalidateBlocks(tables, last, dropped);
}

PageRelease dropGuestBlocksIf(UserTables &tables, uintptr_t address, const physaddr_t *frames,
                              size_t count) {
  size_t dropped = 0;
  uintptr_t last = 0;
  for (size_t i = 0; i < count;) {
    auto at = address + i * kPageSize;
    auto within = (at % kMediumPageSize) / kPageSize;
    auto run = std::min(count - i, kBlockPages - within);
    if (auto *entry = findGuestBlock(tables, at)) {
      auto base = entry->physicalAddress();
      for (size_t page = 0; page < run; ++page) {
        if (frames[i + page] && (frames[i + page] == base + (within + page) * kPageSize)) {
          entry->update(Pte(Pte::Type::kInvalid));
          last = at;
          ++dropped;
          break;
        }
      }
    }
    i += run;
  }
  return invalidateBlocks(tables, last, dropped);
}
} // namespace desktop::kernel
