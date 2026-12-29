/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devicetree reading test
 *   Desktop Kernel Core Component
 **********************************************************/
// devicetree_node.h on the build machine, with a tree that has what the virt board's lacks and a
// Mac's has: buses under buses, some of whose addresses are translated, some of whose devices are
// off or not in memory at all, and Apple's interrupt specifiers.
#include "devicetree_node.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace desktop::kernel::boot {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Builds a flattened tree in the order its calls come.
class Tree {
public:
  Tree &begin(const char *name) {
    cell(kFdtBeginNode);
    bytes(name, strlen(name) + 1);
    return *this;
  }

  Tree &end() {
    cell(kFdtEndNode);
    return *this;
  }

  Tree &cells(const char *name, const std::vector<uint32_t> &values) {
    std::vector<uint32_t> encoded;
    for (auto value : values) {
      encoded.push_back(readBigEndian(value));
    }
    return property(name, encoded.data(), encoded.size() * sizeof(uint32_t));
  }

  // Several strings are one text with NULs between them.
  Tree &text(const char *name, const std::string &value) {
    return property(name, value.c_str(), value.size() + 1);
  }

  Tree &flag(const char *name) { return property(name, nullptr, 0); }

  const FdtHeader *finish() {
    constexpr uint32_t kFdtEnd = 9;
    cell(kFdtEnd);

    // The structure, then the strings, after the header.
    auto structureSize = static_cast<uint32_t>(structure_.size() * sizeof(uint32_t));
    FdtHeader header{};
    header.structureOffset = readBigEndian(sizeof(header));
    header.structureSize = readBigEndian(structureSize);
    header.stringsOffset = readBigEndian(sizeof(header) + structureSize);
    header.stringsSize = readBigEndian(static_cast<uint32_t>(strings_.size()));

    blob_.resize((sizeof(header) + structureSize + strings_.size()) / sizeof(uint32_t) + 1);
    auto at = reinterpret_cast<uint8_t *>(blob_.data());
    memcpy(at, &header, sizeof(header));
    memcpy(at + sizeof(header), structure_.data(), structureSize);
    memcpy(at + sizeof(header) + structureSize, strings_.data(), strings_.size());
    return reinterpret_cast<const FdtHeader *>(blob_.data());
  }

private:
  void cell(uint32_t value) { structure_.push_back(readBigEndian(value)); }

  void bytes(const void *from, size_t size) {
    auto at = structure_.size();
    structure_.resize(at + (size + sizeof(uint32_t) - 1) / sizeof(uint32_t));
    if (size) {
      memcpy(&structure_[at], from, size);
    }
  }

  Tree &property(const char *name, const void *value, size_t size) {
    cell(kFdtProperty);
    cell(static_cast<uint32_t>(size));
    cell(static_cast<uint32_t>(strings_.size()));
    strings_.append(name, strlen(name) + 1);
    bytes(value, size);
    return *this;
  }

  std::vector<uint32_t> structure_;
  std::string strings_;
  std::vector<uint32_t> blob_;
};

constexpr uint32_t kAic = 1;
constexpr uint32_t kGic = 2;
constexpr uint32_t kGpio = 3;

const FdtHeader *build(Tree &tree) {
  tree.begin("").cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.cells("interrupt-parent", {kAic});

  // Its children's addresses are memory's, 64-bit ones.
  tree.begin("soc").text("compatible", "simple-bus").flag("ranges");
  tree.cells("#address-cells", {2}).cells("#size-cells", {2});
  tree.begin("interrupt-controller@28e100000").cells("phandle", {kAic});
  tree.text("compatible", std::string("apple,t6000-aic\0apple,aic2", 26));
  tree.cells("reg", {2, 0x8e100000, 0, 0xc000, 2, 0x8e10c000, 0, 4});
  tree.cells("#interrupt-cells", {4}).end();
  tree.begin("gic@8000000").cells("phandle", {kGic}).text("compatible", "arm,gic-v3");
  tree.cells("#interrupt-cells", {3}).end();
  tree.begin("gpio@1").cells("phandle", {kGpio}).cells("#interrupt-cells", {2}).end();

  // An AIC2's specifiers: shared line 1097, a FIQ, and one on a second die, which no machine here
  // has.
  tree.begin("serial@39b200000").text("compatible", "apple,s5l-uart");
  tree.cells("reg", {3, 0x9b200000, 0, 0x1000});
  tree.cells("interrupts", {0, 0, 1097, 4, 1, 0, 2, 4, 0, 1, 5, 4}).end();

  // Entries to a GPIO controller, to nothing, and to the GIC: shared line 7 on its falling edge,
  // and private line 11.
  tree.begin("mixed@0").text("status", "okay");
  tree.cells("interrupts-extended", {kGpio, 5, 8, 0, kGic, 0, 7, 2, kGic, 1, 11, 4}).end();

  // A bus whose addresses are its own, below another that has none a processor can reach.
  tree.begin("window@500000000").text("compatible", "simple-bus");
  tree.cells("#address-cells", {1}).cells("#size-cells", {1});
  tree.cells("ranges", {0x1000, 5, 0x1000, 0x1000, 0x8000, 6, 0, 0x100});
  tree.begin("inside@1800").cells("reg", {0x1800, 0x800, 0x8000, 0x200, 0x9000, 4}).end();
  tree.end();
  tree.begin("i2c@35040000").cells("#address-cells", {1}).cells("#size-cells", {0});
  tree.begin("codec@4b").cells("reg", {0x4b}).end().end();

  tree.begin("off@0").text("status", "disabled");
  tree.begin("under-off").text("compatible", "test,off").end().end();
  tree.begin("on@0").begin("under-on").text("compatible", "test,off").end().end();
  tree.end();
  tree.end();
  return tree.finish();
}

// Visits the node at a path, which must be there.
template <typename Visit> void at(const FdtHeader *fdt, const char *path, Visit &&visit) {
  auto found = forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.isAt(path, strlen(path))) {
      return false;
    }
    visit(node);
    return true;
  });
  check(path, found);
}

void paths(const FdtHeader *fdt) {
  at(fdt, "/soc/on@0/under-on", [](const DevicetreeNode &node) {
    check("a node's parent", !strcmp(node.parent()->name(), "on@0"));
  });
  check("a path that stops short of a node", !forEachNode(fdt, [](const DevicetreeNode &node) {
          return node.isAt("/under-on", 9) || node.isAt("/soc/on@0/under", 15);
        }));
}

void properties(const FdtHeader *fdt) {
  at(fdt, "/soc/interrupt-controller@28e100000", [](const DevicetreeNode &node) {
    check("the second of two compatibles", node.compatible("apple,aic2"));
    check("part of a compatible", !node.compatible("apple,aic"));
    check("a property that is not there", !node.property("apple"));
    check("the first text", !strcmp(node.property("compatible").text(), "apple,t6000-aic"));
  });
  at(fdt, "/soc", [](const DevicetreeNode &node) {
    check("a flag", node.property("ranges") && !node.property("ranges").length());
  });
}

void enabling(const FdtHeader *fdt) {
  auto parent = "";
  check("a device whose twin is off",
        withCompatible(fdt, "test,off",
                       [&](const DevicetreeNode &node) { parent = node.parent()->name(); }));
  check("a device under one that is off is skipped", !strcmp(parent, "on@0"));
}

void addresses(const FdtHeader *fdt) {
  uint64_t start = 0;
  uint64_t size = 0;
  at(fdt, "/soc/interrupt-controller@28e100000", [&](const DevicetreeNode &node) {
    check("a second register window",
          node.registers(1, start, size) && (start == 0x28e10c000) && (size == 4));
    check("a third there is not", !node.registers(2, start, size));
  });
  at(fdt, "/soc/window@500000000/inside@1800", [&](const DevicetreeNode &node) {
    check("a translated address",
          node.registers(0, start, size) && (start == 0x500001800) && (size == 0x800));
    check("a range larger than its window", !node.registers(1, start, size));
    check("an address in no window", !node.registers(2, start, size));
  });
  at(fdt, "/soc/i2c@35040000/codec@4b", [&](const DevicetreeNode &node) {
    check("an address on a bus that is not memory",
          node.range(0, start, size) && (start == 0x4b) && !node.registers(0, start, size));
  });
}

struct Found {
  uint32_t index;
  DevicetreeInterrupt interrupt;
};

std::vector<Found> interruptsOf(const FdtHeader *fdt, const char *path) {
  std::vector<Found> all;
  DevicetreeInterrupts interrupts(fdt);
  at(fdt, path, [&](const DevicetreeNode &node) {
    interrupts.forEach(node, [&](uint32_t index, const DevicetreeInterrupt &interrupt) {
      all.push_back({index, interrupt});
    });
  });
  return all;
}

void interrupts(const FdtHeader *fdt) {
  auto apple = interruptsOf(fdt, "/soc/serial@39b200000");
  check("an AIC2's interrupts, but for another die's", apple.size() == 2);
  if (apple.size() == 2) {
    check("a line", (apple[0].interrupt.line == 32 + 1097) && apple[0].interrupt.level);
    check("a FIQ", (apple[1].interrupt.line == 16 + 2) && (apple[1].index == 1));
  }

  auto mixed = interruptsOf(fdt, "/soc/mixed@0");
  check("the interrupts that go to the GIC", mixed.size() == 2);
  if (mixed.size() == 2) {
    check("one after those that go elsewhere keeps its place", mixed[0].index == 2);
    check("a falling edge", (mixed[0].interrupt.line == 32 + 7) && !mixed[0].interrupt.level &&
                                mixed[0].interrupt.activeLow);
    check("a private line", mixed[1].interrupt.line == 16 + 11);
  }

  check("a node with none", interruptsOf(fdt, "/soc/on@0").empty());
}
} // namespace
} // namespace desktop::kernel::boot

int main() {
  using namespace desktop::kernel::boot;
  Tree tree;
  auto fdt = build(tree);
  paths(fdt);
  properties(fdt);
  enabling(fdt);
  addresses(fdt);
  interrupts(fdt);
  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  return 0;
}
