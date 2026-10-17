/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Walks of user page tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/pte.h>
#include <kernel/memory.h>

namespace desktop::kernel {

// Bytes one entry covers at a level: a page at level 1, the leaf, and 512 times more at each level
// above. Levels are numbered as on x86-64 on both ports, 4 being the root.
constexpr uintptr_t levelSpan(int level) { return uintptr_t{kPageSize} << (9 * (level - 1)); }

namespace detail {
template <typename Leaf, typename Covered>
void walkUserTable(Pte *table, int level, uintptr_t base, uintptr_t start, uintptr_t end,
                   Leaf &leaf, Covered &covered) {
  auto span = levelSpan(level);
  auto first = (start > base) ? (start - base) / span : 0;

  for (auto index = first; index < 512; ++index) {
    auto from = base + index * span;
    if (from >= end) {
      return;
    }

    auto &entry = table[index];
    if (level == 1) {
      if (!entry.invalid()) {
        leaf(entry, from);
      }
      continue;
    }

    if (!entry.table()) {
      continue;
    }

    auto below = static_cast<Pte *>(physicalAddressToVirtual(entry.physicalAddress()));
    walkUserTable(below, level - 1, from, start, end, leaf, covered);

    // Only tables entirely inside the range, so a caller freeing them never takes one that holds
    // anything outside it. `end - from` rather than `from + span`, which wraps for the last entry.
    if ((from >= start) && (end - from >= span)) {
      covered(entry, below);
    }
  }
}
} // namespace detail

// Visits the user range [start, end) of the address space whose root table is `root`, skipping
// every missing table whole at whatever level it is missing, so the cost follows the tables that
// exist rather than the size of the range. Both bounds are page aligned and at most
// kUserAddressLimit.
//
// `leaf(Pte &entry, uintptr_t address)` is called, in address order, for each leaf entry in the
// range that is not invalid. `covered(Pte &entry, Pte *table)` is called for each entry above the
// leaves whose table lies entirely inside the range, after that table's own entries have been
// visited, so a table's children are offered before the table itself.
//
// User tables never hold large pages, so every present entry above the leaves is a table.
template <typename Leaf, typename Covered>
void walkUserRange(physaddr_t root, uintptr_t start, uintptr_t end, Leaf &&leaf,
                   Covered &&covered) {
  assert(!(start % kPageSize) && !(end % kPageSize) && (end <= kUserAddressLimit));
  if (start >= end) {
    return;
  }

  detail::walkUserTable(static_cast<Pte *>(physicalAddressToVirtual(root)), 4, 0, start, end, leaf,
                        covered);
}

// walkUserRange for a caller with no use for covered tables.
template <typename Leaf>
void walkUserRange(physaddr_t root, uintptr_t start, uintptr_t end, Leaf &&leaf) {
  walkUserRange(root, start, end, leaf, [](Pte &, Pte *) {});
}
} // namespace desktop::kernel
