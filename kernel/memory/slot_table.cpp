/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pageset slot table
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/slot_table.h>

namespace desktop::kernel {

SlotTable::SlotTable(size_t pages, Slot initial, Slot blank, Counted counted, void *owner)
    : height_(heightFor(pages)), root_(initial), initial_(initial), blank_(blank),
      counted_(counted), owner_(owner) {}

SlotTable::~SlotTable() {
  if (nodes_) {
    panic("A pageset slot table was destroyed without being cleared");
  }
}

unsigned SlotTable::heightFor(size_t pages) {
  unsigned height = 0;
  while ((height < kMaxHeight) && (span(height) < pages)) {
    ++height;
  }

  return height;
}

SlotTable::Slot *SlotTable::allocateNode(Slot &address) {
  address = allocatePage(false);
  ++nodes_;
  countKernelPages(KernelUse::kTables, 1);
  counted_(owner_, 1);
  return static_cast<Slot *>(physicalAddressToVirtual(address));
}

void SlotTable::release(Slot entry) {
  freePage(entry & kAddressMask);
  --nodes_;
  countKernelPages(KernelUse::kTables, -1);
  counted_(owner_, -1);
}

SlotTable::Slot SlotTable::split(Slot value) {
  Slot address = 0;
  auto *entries = allocateNode(address);
  for (size_t i = 0; i < kEntries; ++i) {
    entries[i] = value;
  }

  return address | (static_cast<Slot>((value == blank_) ? 0 : kEntries) << kCountShift);
}

void SlotTable::recount(Slot *parent, Slot before, Slot after) {
  if (!parent || ((before == blank_) == (after == blank_))) {
    return;
  }

  auto count = countOf(*parent);
  count = (after == blank_) ? count - 1 : count + 1;
  *parent = (*parent & ~kCountMask) | (static_cast<Slot>(count) << kCountShift);
}

SlotTable::Slot SlotTable::get(size_t index) const {
  auto entry = root_;
  for (auto level = height_; level && !uniform(entry); --level) {
    entry = entriesOf(entry)[position(index, level)];
  }

  return entry;
}

bool SlotTable::stored(size_t index) const {
  auto entry = root_;
  for (auto level = height_; level; --level) {
    if (uniform(entry)) {
      return false;
    }

    entry = entriesOf(entry)[position(index, level)];
  }

  return true;
}

void SlotTable::set(size_t index, Slot value) {
  // The entries from the root down, so a node this write leaves blank can be freed and the count
  // in the entry above it lowered in turn.
  Slot *path[kMaxHeight + 1];
  auto *entry = &root_;
  for (auto level = height_; level; --level) {
    if (uniform(*entry)) {
      if (*entry == value) {
        return;
      }

      panic("A pageset slot without an entry of its own was written");
    }

    path[level] = entry;
    entry = &entriesOf(*entry)[position(index, level)];
  }

  auto before = *entry;
  *entry = value;

  for (unsigned level = 1; level <= height_; ++level) {
    auto *parent = path[level];
    auto held = *parent;
    recount(parent, before, value);
    if (countOf(*parent) || ((before == blank_) == (value == blank_))) {
      return;
    }

    // Every entry of the node is blank, so the entry holding it becomes blank too, which the level
    // above counts.
    release(held);
    *parent = blank_;
    before = held;
    value = blank_;
  }
}

void SlotTable::reserve(size_t first, size_t count) {
  if (count && height_) {
    reserveIn(nullptr, root_, height_, 0, first, first + count);
  }
}

void SlotTable::reserveIn(Slot *parent, Slot &entry, unsigned level, size_t base, size_t first,
                          size_t end) {
  if (uniform(entry)) {
    auto before = entry;
    entry = split(before);
    recount(parent, before, entry);
  }

  if (level == 1) {
    return;
  }

  auto *entries = entriesOf(entry);
  auto width = span(level - 1);
  auto low = (std::max(first, base) - base) / width;
  auto high = (std::min(end, base + span(level)) - base - 1) / width;
  for (auto i = low; i <= high; ++i) {
    reserveIn(&entry, entries[i], level - 1, base + i * width, first, end);
  }
}

void SlotTable::fill(size_t first, size_t count, Slot from, Slot to) {
  if (!count || (from == to)) {
    return;
  }

  if (!uniform(from) || !uniform(to)) {
    panic("A pageset slot table was filled with a value that cannot stand for a span");
  }

  // Splitting changes no slot, so running out of memory here leaves the table as it was. An entry
  // reaching outside the range contains one of its ends, so these are the only ones to split.
  auto end = first + count;
  splitEdge(first, end, first, from);
  splitEdge(first, end, end - 1, from);

  fillIn(nullptr, root_, height_, 0, first, end, from, to);
}

void SlotTable::splitEdge(size_t first, size_t end, size_t index, Slot from) {
  Slot *parent = nullptr;
  auto *entry = &root_;
  for (auto level = height_; level; --level) {
    if (uniform(*entry)) {
      auto base = index & ~(span(level) - 1);
      if ((*entry != from) || ((base >= first) && (base + span(level) <= end))) {
        return;
      }

      auto before = *entry;
      *entry = split(before);
      recount(parent, before, *entry);
    }

    parent = entry;
    entry = &entriesOf(*entry)[position(index, level)];
  }
}

void SlotTable::fillIn(Slot *parent, Slot &entry, unsigned level, size_t base, size_t first,
                       size_t end, Slot from, Slot to) {
  auto before = entry;
  if (!level || uniform(entry)) {
    if (entry != from) {
      return;
    }

    if (level && ((base < first) || (base + span(level) > end))) {
      panic("A pageset slot table filled past the end of a range");
    }

    entry = to;
    recount(parent, before, to);
    return;
  }

  auto *entries = entriesOf(entry);
  auto width = span(level - 1);
  auto low = (std::max(first, base) - base) / width;
  auto high = (std::min(end, base + span(level)) - base - 1) / width;
  for (auto i = low; i <= high; ++i) {
    fillIn(&entry, entries[i], level - 1, base + i * width, first, end, from, to);
  }

  // Also frees a node left blank by an earlier reserve() that nothing wrote.
  if (!countOf(entry)) {
    release(entry);
    entry = blank_;
    recount(parent, before, blank_);
  }
}

void SlotTable::grow(size_t pages) {
  while (span(height_) < pages) {
    if (height_ == kMaxHeight) {
      panic("A pageset slot table grew past its largest height");
    }

    // A root holding the initial value already describes the larger table.
    if (root_ != initial_) {
      Slot address = 0;
      auto *entries = allocateNode(address);
      entries[0] = root_;
      for (size_t i = 1; i < kEntries; ++i) {
        entries[i] = initial_;
      }

      size_t count = ((root_ != blank_) ? 1 : 0) + ((initial_ != blank_) ? kEntries - 1 : 0);
      root_ = address | (static_cast<Slot>(count) << kCountShift);
    }

    ++height_;
  }
}

size_t SlotTable::nextStored(size_t index, size_t end) const {
  while (index < end) {
    auto entry = root_;
    auto level = height_;
    while (level && !uniform(entry)) {
      entry = entriesOf(entry)[position(index, level)];
      --level;
    }

    if (!level) {
      return index;
    }

    index = (index | (span(level) - 1)) + 1;
  }

  return end;
}
} // namespace desktop::kernel
