/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pageset slot table
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>

namespace desktop::kernel {

// One 64-bit slot per page of a pageset, kept like a page table so that a range nobody has touched
// costs nothing however large it is.
//
// Each node is one page from the allocator holding 512 entries, reached through the direct map. An
// entry above the leaves holds either a node one level down or a single slot value standing for
// every slot it covers. Only a value with bit zero set can stand for a span; a value with it clear
// (in a pageset, a present page) has to be in a leaf. The root entry lives in the table, which is
// only as tall as its size needs: a one-page table is just its root slot, and up to 512 pages need
// one leaf.
//
// An entry holding a node also counts, in its low bits, the node's entries that differ from
// `blank`. When that count falls to zero the node is freed and the entry becomes `blank`, so a span
// written and emptied again returns to costing nothing.
//
// reserve(), fill() and grow() allocate nodes, and are the only calls that can throw. Each throws
// OutOfMemoryException with every slot as it was. Nodes come from the page allocator rather than
// the heap, so the table can grow under a spinlock, as producing a page can.
//
// No lock of its own: its pageset holds pagesLock_ around every call. Node pages are counted as
// KernelUse::kTables, and reported to the owner as they come and go so it can charge them.
class SlotTable {
public:
  using Slot = uint64_t;

  // Called with the change in nodes as each is allocated or freed, under the caller's lock.
  using Counted = void (*)(void *owner, int64_t pages);

  static constexpr unsigned kShift = 9;
  static constexpr size_t kEntries = size_t{1} << kShift;

  // Enough levels for 2^54 pages, more than a 64-bit byte size can describe.
  static constexpr unsigned kMaxHeight = 6;

  // Every slot starts as `initial`, as does every slot grow() adds. Both values must have bit zero
  // set. Allocates nothing.
  SlotTable(size_t pages, Slot initial, Slot blank, Counted counted, void *owner);

  // The owner calls clear() first, while it can still be told about the nodes freed.
  ~SlotTable();

  SlotTable(const SlotTable &) = delete;
  SlotTable &operator=(const SlotTable &) = delete;

  Slot get(size_t index) const;

  // Whether a slot has an entry of its own, in a leaf or as the root of a one-page table, so set()
  // may change it.
  bool stored(size_t index) const;

  // Writes one slot, which must be stored unless it already holds `value`; anything else panics.
  // Never allocates, but frees any node this leaves blank.
  void set(size_t index, Slot value);

  // Gives every slot in a range an entry of its own.
  void reserve(size_t first, size_t count);

  // Changes every slot in a range holding `from` to `to`, which must both have bit zero set. A span
  // of the range one entry holds changes as that entry, so only the range's two ends can need
  // nodes.
  void fill(size_t first, size_t count, Slot from, Slot to);

  // Makes room for at least `pages` slots. Can stop a level short when out of memory, which leaves
  // the table valid for the size it had.
  void grow(size_t pages);

  // The first stored slot in [index, end), or `end`. A span held by one entry is skipped in one
  // step, so walking a sparse table costs what is stored rather than its size.
  size_t nextStored(size_t index, size_t end) const;

  // Calls `each(index, pages, slot)` for each run of [first, first + count): a stored slot (one
  // page), or the part of a span one entry holds. Returns false as soon as `each` does.
  template <typename Each> bool visit(size_t first, size_t count, Each &&each) const;

  // Calls `each(slot)` for every stored slot, then frees every node and returns the table to what
  // it was when constructed. For the owner's destructor, which frees what the slots refer to.
  template <typename Each> void clear(Each &&each);

  // Pages the table's nodes occupy.
  size_t nodes() const { return nodes_; }

private:
  static constexpr Slot kAddressMask = ~static_cast<Slot>(kPageSize - 1);
  static constexpr unsigned kCountShift = 1;
  static constexpr Slot kCountMask = Slot{0x7ff} << kCountShift;
  static_assert(kEntries <= (kCountMask >> kCountShift));

  // Whether an entry above the leaves holds a value for its whole span rather than a node.
  static bool uniform(Slot entry) { return entry & 0x1; }

  static Slot *entriesOf(Slot entry) {
    return static_cast<Slot *>(physicalAddressToVirtual(entry & kAddressMask));
  }

  static size_t countOf(Slot entry) { return (entry & kCountMask) >> kCountShift; }

  // Slots an entry at `level` covers. Slots are level zero.
  static size_t span(unsigned level) { return size_t{1} << (kShift * level); }

  // Which entry of the node held by an entry at `level` covers `index`.
  static size_t position(size_t index, unsigned level) {
    return (index >> (kShift * (level - 1))) & (kEntries - 1);
  }

  static unsigned heightFor(size_t pages);

  // A node every entry of which holds `value`, returned as the entry that holds it. Throws when out
  // of memory.
  Slot split(Slot value);

  // Allocates a node, or frees the one an entry holds, and counts it.
  Slot *allocateNode(Slot &address);
  void release(Slot entry);

  // Changes the count in `parent`, the entry holding the node `before` was in, for that entry now
  // holding `after`. Does nothing for the root, which has no parent.
  void recount(Slot *parent, Slot before, Slot after);

  // fill()'s first pass: walks toward `index`, splitting each entry that holds `from` and reaches
  // outside [first, end).
  void splitEdge(size_t first, size_t end, size_t index, Slot from);

  // fill()'s second pass over one entry at `level`, covering slots from `base`.
  void fillIn(Slot *parent, Slot &entry, unsigned level, size_t base, size_t first, size_t end,
              Slot from, Slot to);

  void reserveIn(Slot *parent, Slot &entry, unsigned level, size_t base, size_t first, size_t end);

  template <typename Each> void clearIn(Slot entry, unsigned level, Each &each);

  unsigned height_;
  Slot root_;
  const Slot initial_;
  const Slot blank_;
  const Counted counted_;
  void *const owner_;
  size_t nodes_ = 0;
};

template <typename Each> bool SlotTable::visit(size_t first, size_t count, Each &&each) const {
  auto end = first + count;
  for (auto index = first; index < end;) {
    auto entry = root_;
    auto level = height_;
    while (level && !uniform(entry)) {
      entry = entriesOf(entry)[position(index, level)];
      --level;
    }

    auto next = level ? std::min((index | (span(level) - 1)) + 1, end) : index + 1;
    if (!each(index, next - index, entry)) {
      return false;
    }

    index = next;
  }

  return true;
}

template <typename Each> void SlotTable::clear(Each &&each) {
  clearIn(root_, height_, each);
  root_ = initial_;
}

template <typename Each> void SlotTable::clearIn(Slot entry, unsigned level, Each &each) {
  if (!level) {
    each(entry);
    return;
  }

  if (uniform(entry)) {
    return;
  }

  auto *entries = entriesOf(entry);
  for (size_t i = 0; i < kEntries; ++i) {
    clearIn(entries[i], level - 1, each);
  }

  release(entry);
}
} // namespace desktop::kernel
