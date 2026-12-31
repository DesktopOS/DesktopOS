/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Adding to a devicetree, test
 *   Desktop Boot Loader
 **********************************************************/
// The loader's copy of a devicetree, on the build machine, read back with the reader the kernel
// uses.
#include "devicetree.h"

#include <cstdio>
#include <cstring>
#include <devicetree_builder.h>
#include <iterator>
#include <string>
#include <vector>

namespace desktop::efi {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

constexpr uint32_t kTries = 0x02000000;
constexpr uint8_t kSeed[5] = {1, 2, 3, 4, 5};
constexpr ChosenProperty kAdded[] = {
    {"bootargs", "log=info", 9},
    {"desktop,boot-tries", &kTries, sizeof(kTries)},
    {"rng-seed", kSeed, sizeof(kSeed)},
    {"desktop,boot-fell-back", nullptr, 0},
};

// The copy, or nothing if it could not be made.
std::vector<uint64_t> copyOf(const FdtHeader *from) {
  DevicetreeCopy copy(from, kAdded, std::size(kAdded));
  std::vector<uint64_t> into((copy.room() + 7) / 8 + 1, ~uint64_t{0});
  if (!copy.room() || !copy.write(into.data())) {
    return {};
  }
  auto header = reinterpret_cast<const FdtHeader *>(into.data());
  check("a copy fits in the room it asks for", readBigEndian(header->totalSize) <= copy.room());
  check("nothing is written past the room asked for", into.back() == ~uint64_t{0});
  return into;
}

DevicetreeProperty find(const FdtHeader *fdt, const char *path, const char *name) {
  DevicetreeProperty found;
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.isAt(path, std::strlen(path))) {
      return false;
    }
    found = node.property(name);
    return true;
  });
  return found;
}

void checkAdded(const char *what, const FdtHeader *fdt) {
  std::printf("%s\n", what);
  check("the command line is the loader's",
        !std::strcmp(find(fdt, "/chosen", "bootargs").text(), "log=info"));
  auto tries = find(fdt, "/chosen", "desktop,boot-tries");
  check("a number reads back", (tries.cells() == 1) && (tries.cell(0) == 2));
  auto seed = find(fdt, "/chosen", "rng-seed");
  check("bytes that are not whole cells read back",
        (seed.length() == sizeof(kSeed)) && !std::memcmp(seed.bytes(), kSeed, sizeof(kSeed)));
  auto flag = find(fdt, "/chosen", "desktop,boot-fell-back");
  check("a flag is there and empty", flag && !flag.length());

  unsigned chosen = 0;
  unsigned lines = 0;
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    chosen += node.isAt("/chosen", 7);
    lines += node.isAt("/chosen", 7) && node.property("bootargs");
    return false;
  });
  check("there is one /chosen", (chosen == 1) && (lines == 1));
}

void replaces() {
  DevicetreeBuilder tree;
  tree.begin("").cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.begin("chosen").text("bootargs", "quiet, and longer than the loader's");
  tree.text("stdout-path", "/soc/serial@10");
  tree.begin("framebuffer@0").text("compatible", "simple-framebuffer").text("bootargs", "kept");
  tree.end().end();
  tree.begin("soc").text("bootargs", "kept");
  tree.begin("chosen").text("bootargs", "kept").end();
  tree.begin("serial@10").cells("reg", {0, 0x10, 0, 0x4000}).end().end();
  tree.end();

  auto copied = copyOf(tree.finish());
  check("a tree is copied", !copied.empty());
  if (copied.empty()) {
    return;
  }
  auto fdt = reinterpret_cast<const FdtHeader *>(copied.data());
  checkAdded("A tree with a /chosen", fdt);
  check("what the loader does not give stays",
        !std::strcmp(find(fdt, "/chosen", "stdout-path").text(), "/soc/serial@10"));
  check("nodes under /chosen keep theirs",
        !std::strcmp(find(fdt, "/chosen/framebuffer@0", "bootargs").text(), "kept"));
  check("so do other nodes, and another of that name",
        !std::strcmp(find(fdt, "/soc", "bootargs").text(), "kept") &&
            !std::strcmp(find(fdt, "/soc/chosen", "bootargs").text(), "kept"));
  check("a node after it reads back", find(fdt, "/soc/serial@10", "reg").cells() == 4);
}

void adds() {
  DevicetreeBuilder tree;
  tree.begin("").cells("#address-cells", {2});
  tree.begin("memory@0").cells("reg", {0, 0, 1, 0}).end().end();
  auto copied = copyOf(tree.finish());
  check("a tree with no /chosen is copied", !copied.empty());
  if (!copied.empty()) {
    auto fdt = reinterpret_cast<const FdtHeader *>(copied.data());
    checkAdded("A tree without a /chosen", fdt);
    check("its memory reads back", find(fdt, "/memory@0", "reg").cell(2) == 1);
  }
}

void reserves() {
  DevicetreeBuilder tree;
  tree.begin("").end();
  auto copied = copyOf(tree.finish());
  if (copied.empty()) {
    check("an empty tree is copied", false);
    return;
  }

  auto entry = [&](uint32_t index) {
    auto fdt = reinterpret_cast<const FdtHeader *>(copied.data());
    auto at = readBigEndian(fdt->reservedMemoryOffset);
    check("the list is aligned", !(at % 8));
    auto cells = reinterpret_cast<const uint32_t *>(reinterpret_cast<const uint8_t *>(fdt) + at);
    DevicetreeProperty pair(cells + 4 * index, 16);
    return std::pair(pair.number(0, 2), pair.number(2, 2));
  };
  check("nothing is reserved to begin with", entry(0) == std::pair<uint64_t, uint64_t>(0, 0));
  for (uint32_t i = 0; i < kMaxReservations; ++i) {
    DevicetreeCopy::reserveMemory(copied.data(), i, 0x1'0000'0000 * i, 0x1000 * (i + 1));
  }
  check("a full list reads back and still ends",
        (entry(3) == std::pair<uint64_t, uint64_t>(0x3'0000'0000, 0x4000)) &&
            (entry(kMaxReservations) == std::pair<uint64_t, uint64_t>(0, 0)));
  checkAdded("A tree whose list is full", reinterpret_cast<const FdtHeader *>(copied.data()));
}

// Trees that are not well formed are refused, whichever word is wrong, and nothing outside them is
// read, which the address sanitizer sees to.
void refuses() {
  DevicetreeBuilder tree;
  tree.begin("").text("compatible", "test").begin("chosen").text("bootargs", "x").end().end();
  auto whole = tree.finish();
  auto size = readBigEndian(whole->totalSize);
  std::vector<uint32_t> damaged(size / 4);
  auto copies = 0;
  for (size_t word = 0; word < damaged.size(); ++word) {
    for (uint32_t value : {0u, 0xffffffffu, 0x01000000u, 0x02000000u, 0x03000000u, 0x7fffffffu}) {
      std::memcpy(damaged.data(), whole, size);
      damaged[word] = value;
      auto header = reinterpret_cast<const FdtHeader *>(damaged.data());
      if (readBigEndian(header->totalSize) == size) {
        copies += !copyOf(header).empty();
      }
    }
  }
  check("some damage is refused", copies < static_cast<int>(damaged.size() * 6));

  // Its properties are written once, so a tree cannot make the copy outgrow its room.
  DevicetreeBuilder twice;
  twice.begin("");
  for (unsigned i = 0; i < 100; ++i) {
    twice.begin("chosen").end();
  }
  check("a tree with /chosen many times is copied", !copyOf(twice.end().finish()).empty());

  std::memcpy(damaged.data(), whole, size);
  damaged[0] = 0;
  check("what is not a devicetree is refused",
        copyOf(reinterpret_cast<const FdtHeader *>(damaged.data())).empty());
}

int run() {
  replaces();
  adds();
  reserves();
  refuses();
  std::printf(failures ? "%d check(s) failed.\n" : "All checks passed.\n", failures);
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::efi

int main() { return desktop::efi::run(); }
