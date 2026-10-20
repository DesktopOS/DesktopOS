/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pageset slot table self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/slot_table.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

// The values a pageset uses for an unclaimed and a claimed, empty page, and a present one.
constexpr SlotTable::Slot kUnclaimed = 0x1;
constexpr SlotTable::Slot kClaimed = 0x3;
constexpr SlotTable::Slot kPage = 0x5000;

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}

// What the table reported, which must always agree with what it says it holds.
void countNodes(void *owner, int64_t pages) { *static_cast<int64_t *>(owner) += pages; }

// The pages of a range stored and held by spans, as visit() reports them.
struct Runs {
  size_t stored = 0;
  size_t spanned = 0;
};

Runs runsOf(const SlotTable &table, size_t first, size_t count) {
  Runs runs;
  table.visit(first, count, [&runs](size_t, size_t pages, SlotTable::Slot) {
    (pages == 1 ? runs.stored : runs.spanned) += pages;
    return true;
  });

  return runs;
}

// A one-page table is only its root, until it grows past one page.
void checkSmall() {
  int64_t counted = 0;
  SlotTable table(1, kClaimed, kClaimed, countNodes, &counted);
  expect(table.stored(0), "A one-page slot table's only slot has no entry of its own");

  table.set(0, kPage);
  expect((table.get(0) == kPage) && !table.nodes(), "A one-page slot table needed a node");

  // Its slot is a page, which no span can stand for, so growing puts it in a leaf.
  table.grow(2);
  expect((table.get(0) == kPage) && (table.get(1) == kClaimed) && (table.nodes() == 1) &&
             (counted == 1),
         "Growing a one-page slot table lost its slot");

  // Emptying the leaf frees it.
  table.set(0, kClaimed);
  expect(!table.nodes() && !counted && (table.get(0) == kClaimed) && !table.stored(0),
         "A slot table kept a leaf whose every slot is blank");
}

// A table of 2^40 slots, which no flat table could hold.
void checkLarge() {
  constexpr size_t kPages = size_t{1} << 40;
  int64_t counted = 0;
  SlotTable table(kPages, kUnclaimed, kClaimed, countNodes, &counted);
  expect((table.get(kPages - 1) == kUnclaimed) && !table.stored(5) &&
             (table.nextStored(0, kPages) == kPages),
         "A new slot table holds something");

  // The root covers more than the table's size, and slots past the end keep the initial value, so
  // a whole-table fill needs at most the path to its last slot.
  table.fill(0, kPages, kUnclaimed, kClaimed);
  auto baseline = table.nodes();
  expect((table.get(0) == kClaimed) && (table.get(kPages - 1) == kClaimed) &&
             (baseline <= SlotTable::kMaxHeight) && (counted == static_cast<int64_t>(baseline)),
         "Filling a whole slot table needed more than the path to its end");

  // A range with unaligned ends needs a path to each end, and only those.
  constexpr size_t kFirst = 10;
  constexpr size_t kEnd = (size_t{1} << 30) + 7;
  table.fill(kFirst, kEnd - kFirst, kClaimed, kUnclaimed);
  expect((table.get(kFirst - 1) == kClaimed) && (table.get(kFirst) == kUnclaimed) &&
             (table.get(kEnd - 1) == kUnclaimed) && (table.get(kEnd) == kClaimed) &&
             (table.get(kPages / 2) == kClaimed),
         "Filling part of a slot table changed the wrong slots");
  expect((table.nodes() > baseline) && (table.nodes() <= baseline + 2 * SlotTable::kMaxHeight) &&
             (counted == static_cast<int64_t>(table.nodes())),
         "Filling part of a slot table built more than the paths to its ends");

  auto runs = runsOf(table, 0, kPages);
  expect((runs.stored + runs.spanned == kPages) && (runs.stored <= 2 * SlotTable::kEntries),
         "Visiting a slot table did not cover it in spans and stored slots");

  // Filling it back leaves those nodes blank, and they go.
  table.fill(kFirst, kEnd - kFirst, kUnclaimed, kClaimed);
  expect((table.nodes() == baseline) && (counted == static_cast<int64_t>(baseline)),
         "A slot table filled back to blank kept nodes");

  // Reserving gives slots entries, a write makes one a page, and writing it back frees every node
  // the path to it needed.
  constexpr size_t kAt = (size_t{1} << 39) + 12345;
  table.reserve(kAt, 3);
  expect(table.stored(kAt) && table.stored(kAt + 2) && (table.get(kAt) == kClaimed),
         "Reserved slots have no entries of their own");

  table.set(kAt + 1, kPage);
  expect((table.get(kAt + 1) == kPage) && (table.nextStored(0, kPages) == (kAt & ~size_t{511})) &&
             (table.nextStored(kAt + 512, kPages) == kPages),
         "A slot table's stored slots were not found where they are");

  table.set(kAt + 1, kClaimed);
  expect((table.nodes() == baseline) && (counted == static_cast<int64_t>(baseline)),
         "Writing a slot table's only page back to blank kept nodes");

  // Clearing visits every stored slot and frees what holds them.
  table.reserve(0, 1);
  table.set(0, kPage);
  table.reserve(kPages - 1, 1);
  table.set(kPages - 1, kPage);
  size_t pages = 0;
  size_t visited = 0;
  table.clear([&](SlotTable::Slot slot) {
    ++visited;
    pages += (slot == kPage) ? 1 : 0;
  });

  expect((pages == 2) && (visited == 2 * SlotTable::kEntries) && !table.nodes() && !counted,
         "Clearing a slot table missed a slot or kept a node");
}

// Growing keeps what the table held, and whatever it grows into starts as the initial value.
void checkGrowth() {
  int64_t counted = 0;
  SlotTable table(3, kUnclaimed, kClaimed, countNodes, &counted);
  table.fill(0, 3, kUnclaimed, kClaimed);
  table.reserve(1, 1);
  table.set(1, kPage);

  table.grow(size_t{1} << 20);
  expect((table.get(0) == kClaimed) && (table.get(1) == kPage) && (table.get(3) == kUnclaimed) &&
             (table.get((size_t{1} << 20) - 1) == kUnclaimed) && (table.nodes() == 3) &&
             (counted == 3),
         "Growing a slot table changed what it held");

  table.clear([](SlotTable::Slot) {});

  // A root holding the initial value already describes any larger table.
  SlotTable uniform(1, kClaimed, kClaimed, countNodes, &counted);
  uniform.grow(size_t{1} << 30);
  expect(!uniform.nodes() && (uniform.get((size_t{1} << 30) - 1) == kClaimed),
         "Growing an empty slot table built nodes");
}
} // namespace

void slotTableSelfTest() {
  checkSmall();
  checkLarge();
  checkGrowth();
}
} // namespace desktop::kernel
#endif
