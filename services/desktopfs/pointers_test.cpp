/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "pointers.h"

#include <stdio.h>

// desktopfs's sparse pointer list (pointers.h) against a plain vector of the same pointers, at the
// edges of its runs: lengths that end inside one, holes set where none is held, and runs of blocks
// and of holes that cross from one run to the next or stop at one not held.
namespace {

using desktop::filesystem::desktopfs::Pointer;
using desktop::filesystem::desktopfs::Pointers;

// The length of a run, as a 64-bit count, since indices are.
constexpr uint64_t kFanout = desktop::filesystem::desktopfs::kFanout;

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "pointers-test: %s.\n", what);
    ++failures;
  }
}

Pointer block(uint64_t number, uint16_t key = 0) {
  Pointer pointer;
  pointer.block = number;
  pointer.key = key;
  return pointer;
}

// Whether the list reads as `plain` everywhere, and lists the same pointers that are not holes.
bool same(const Pointers &list, const std::vector<Pointer> &plain) {
  if (list.size() != plain.size()) {
    return false;
  }
  for (uint64_t index = 0; index < plain.size() + kFanout; ++index) {
    auto expected = (index < plain.size()) ? plain[index].block : uint64_t{0};
    if (list[index].block != expected) {
      return false;
    }
  }

  std::vector<uint64_t> visited;
  list.each([&](uint64_t index, const Pointer &) { visited.push_back(index); });
  std::vector<uint64_t> stepped;
  for (auto index = list.next(0); index < list.size(); index = list.next(index + 1)) {
    stepped.push_back(index);
  }
  std::vector<uint64_t> wanted;
  for (uint64_t index = 0; index < plain.size(); ++index) {
    if (plain[index].block) {
      wanted.push_back(index);
    }
  }
  return (visited == wanted) && (stepped == wanted) && (list.count() == wanted.size()) &&
         (list.heldCount() == wanted.size());
}

} // namespace

int main() {
  Pointers list;
  std::vector<Pointer> plain;
  auto set = [&](uint64_t index, Pointer pointer) {
    list.set(index, pointer);
    if (index >= plain.size()) {
      plain.resize(index + 1);
    }
    plain[index] = pointer;
  };
  auto resize = [&](uint64_t size) {
    list.resize(size);
    plain.resize(size);
  };

  expect(list.empty() && !list[5].block && (list.next(0) == 0), "an empty list holds nothing");

  // A hole set past the end lengthens the list and holds nothing.
  set(3 * kFanout + 7, {});
  expect(same(list, plain) && !list.held(), "a hole past the end holds no run");

  set(5, block(100));
  set(kFanout - 1, block(101));
  set(kFanout, block(102));
  set(2 * kFanout + 1, block(200));
  expect(same(list, plain) && (list.held() == 3), "set reads back");

  // Shortened inside a run, and lengthened again: what was past the shorter end is a hole.
  resize(kFanout + 1);
  expect(same(list, plain) && (list.held() == 2), "shortening drops what is past the end");
  resize(3 * kFanout);
  expect(same(list, plain) && !list[2 * kFanout + 1].block, "lengthening adds holes");
  resize(kFanout - 1);
  expect(same(list, plain) && (list.held() == 1), "shortening to a run's end drops the next run");
  resize(0);
  expect(same(list, plain) && !list.held(), "shortening to nothing holds nothing");

  // Ranges of each().
  resize(4 * kFanout);
  for (uint64_t index = 0; index < 4 * kFanout; index += 37) {
    set(index, block(1000 + index));
  }
  std::vector<uint64_t> ranged;
  list.each(40, 3 * kFanout, [&](uint64_t index, const Pointer &) { ranged.push_back(index); });
  std::vector<uint64_t> wanted;
  for (uint64_t index = 0; index < 4 * kFanout; index += 37) {
    if ((index >= 40) && (index < 3 * kFanout)) {
      wanted.push_back(index);
    }
  }
  expect(same(list, plain) && (ranged == wanted), "each() keeps to its range");

  // Runs of blocks: across a run's end into the next, stopped by a block out of order, by a key,
  // by a hole and by a run not held, and by the limit.
  Pointers runs;
  runs.resize(5 * kFanout);
  for (uint64_t index = kFanout - 4; index < kFanout + 4; ++index) {
    runs.set(index, block(500 + index));
  }
  expect(runs.consecutive(kFanout - 4, 100) == 8, "a run of blocks crosses into the next run");
  expect(runs.consecutive(kFanout - 4, 3) == 3, "a run of blocks stops at the limit");
  runs.set(kFanout + 1, block(500 + kFanout + 1, 2));
  expect(runs.consecutive(kFanout - 4, 100) == 5, "a run of blocks stops at another key");
  runs.set(kFanout + 1, block(9));
  expect(runs.consecutive(kFanout - 4, 100) == 5, "a run of blocks stops at a block elsewhere");
  for (uint64_t index = 2 * kFanout - 2; index < 2 * kFanout; ++index) {
    runs.set(index, block(700 + index));
  }
  expect(runs.consecutive(2 * kFanout - 2, 100) == 2, "a run of blocks stops at a run not held");
  runs.set(3 * kFanout + 10, block(900));
  runs.set(3 * kFanout + 11, block(901));
  runs.set(3 * kFanout + 12, {});
  expect(runs.consecutive(3 * kFanout + 10, 100) == 2, "a run of blocks stops at a hole");

  // Runs of holes: up to the next block, whatever runs are not held between, or to the end.
  expect(runs.consecutive(2 * kFanout, 1000) == kFanout + 10, "a run of holes ends at a block");
  expect(runs.consecutive(3 * kFanout + 12, 1000) == 2 * kFanout - 12,
         "a run of holes ends at the end");
  expect(runs.consecutive(3 * kFanout + 12, 5) == 5, "a run of holes stops at the limit");
  expect(runs.consecutive(5 * kFanout, 5) == 0, "nothing runs past the end");

  // Runs held and let go of: one held as a node reads it, cut to the list's end, and one dropped
  // reads as holes.
  Pointers nodes;
  nodes.resize(kFanout + 3);
  std::vector<Pointer> node(kFanout);
  for (uint64_t slot = 0; slot < kFanout; ++slot) {
    node[slot] = block(3000 + slot);
  }
  nodes.hold(1, node);
  expect(nodes.holds(1) && (nodes[kFanout + 2].block == 3002) && !nodes[kFanout + 3].block,
         "a run held is cut to the list's end");
  std::vector<uint64_t> held;
  nodes.eachRun([&](uint64_t run) {
    held.push_back(run);
    nodes.drop(run);
  });
  expect((held == std::vector<uint64_t>{1}) && !nodes.held() && !nodes[kFanout].block,
         "a run dropped reads as holes");

  // The count covers runs not held: holding and dropping one leave it, and a block set over a block
  // or a hole over a hole changes nothing.
  Pointers counted;
  counted.resize(2 * kFanout);
  counted.setCount(40);
  counted.hold(1, node);
  counted.set(kFanout, block(4000));
  counted.set(kFanout + 1, {});
  counted.set(5, {});
  expect(counted.count() == 39, "a hole over a block takes one from the count");
  counted.set(6, block(4001));
  counted.drop(1);
  expect(counted.count() == 40, "a block over a hole adds one, and dropping a run none");

  return failures ? 1 : 0;
}
