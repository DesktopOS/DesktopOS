/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devicetree reading
 *   Desktop Common Component
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// Reading a flattened devicetree: its nodes, their properties, and the two things that depend on a
// node's ancestors, where its registers are and what its interrupts are numbered. What boot wants
// to know is built on this in kernel/machine/arm64/devicetree.cpp, and what drivers do in
// services/devicetree.
//
// Nothing here allocates, logs or throws, since placeKernel reads the tree before any of that
// works.
namespace desktop {
// The header of the blob. Every field is big-endian, as everything else in it is.
struct FdtHeader {
  uint32_t magic;
  uint32_t totalSize;
  uint32_t structureOffset;
  uint32_t stringsOffset;
  uint32_t reservedMemoryOffset;
  uint32_t version;
  uint32_t lastCompatibleVersion;
  uint32_t bootPhysicalCpu;
  uint32_t stringsSize;
  uint32_t structureSize;
};
static_assert(sizeof(FdtHeader) == 40);

constexpr uint32_t kFdtMagic = 0xd00dfeed;

// The most a boot loader may give the kernel, by the arm64 boot protocol.
constexpr uint32_t kMaxDevicetreeSize = 0x200000;

inline uint32_t readBigEndian(uint32_t value) { return __builtin_bswap32(value); }

// A property's value: a run of 32-bit cells, a string, a list of strings, or bytes.
class DevicetreeProperty {
public:
  DevicetreeProperty() = default;
  DevicetreeProperty(const uint32_t *value, uint32_t length) : value_(value), length_(length) {}

  // Whether the node has the property. One with no value, as a flag has, is there and empty.
  explicit operator bool() const { return value_; }

  uint32_t length() const { return length_; }
  const uint8_t *bytes() const { return reinterpret_cast<const uint8_t *>(value_); }

  uint32_t cells() const { return length_ / sizeof(uint32_t); }
  uint32_t cell(uint32_t index) const { return readBigEndian(value_[index]); }

  // `count` cells from `index` as one number. Read a cell at a time, since a value is aligned to
  // four bytes only.
  uint64_t number(uint32_t index, uint32_t count) const;

  // The first string, or an empty one if it does not end inside the value.
  const char *text() const;

  // The string after `previous`, or the first for null. Null after the last.
  const char *next(const char *previous) const;
  bool contains(const char *wanted) const;

private:
  const uint32_t *value_ = nullptr;
  uint32_t length_ = 0;
};

// A node, valid only while forEachNode is visiting it or something below it.
class DevicetreeNode {
public:
  const char *name() const { return name_; }

  // Null for the root.
  const DevicetreeNode *parent() const { return parent_; }

  DevicetreeProperty property(const char *name) const;

  // The property's first cell, or `otherwise` if there is none.
  uint32_t cell(const char *name, uint32_t otherwise) const;

  bool compatible(const char *wanted) const { return property("compatible").contains(wanted); }

  // Whether the firmware says to use the device: neither it nor what it is under has a status other
  // than okay.
  bool enabled() const;

  // Whether this is the node `path` names, such as /soc/serial@39b200000. `length` leaves out what
  // follows the path, such as the options of a stdout-path.
  bool isAt(const char *path, size_t length) const;

  uint32_t phandle() const;

  // One of the ranges in `reg`: an address on the bus the node is on, which `reach` turns into a
  // physical address.
  bool range(uint32_t index, uint64_t &address, uint64_t &size) const;

  // Turns an address on the bus this node is on, the start of `size` bytes, into a physical
  // address. False if a processor cannot reach it: the bus is not one of memory, as I2C's is not,
  // or it is outside the bus's windows, or the bus needs a driver to say where they are, as PCI's
  // does.
  bool reach(uint64_t &address, uint64_t size) const;

  // Both at once.
  bool registers(uint32_t index, uint64_t &physical, uint64_t &size) const;

private:
  template <typename Visit> friend bool forEachNode(const FdtHeader *fdt, Visit &&visit);

  const char *strings_ = nullptr;
  const char *name_ = nullptr;
  const DevicetreeNode *parent_ = nullptr;

  // The structure block from the node's first property, which come before the nodes under it.
  const uint32_t *properties_ = nullptr;
};

constexpr uint32_t kFdtBeginNode = 1;
constexpr uint32_t kFdtEndNode = 2;
constexpr uint32_t kFdtProperty = 3;
constexpr uint32_t kFdtNop = 4;
constexpr uint32_t kFdtEnd = 9;

// Deeper than any tree a board here has. A node any deeper is left out, where walking a corrupt
// tree without a bound could overflow the boot stack.
constexpr unsigned kMaxNodeDepth = 16;

// Calls `visit` with each node, parents first, until it returns true, and returns whether it did.
template <typename Visit> bool forEachNode(const FdtHeader *fdt, Visit &&visit) {
  auto base = reinterpret_cast<const uint8_t *>(fdt);
  auto at = reinterpret_cast<const uint32_t *>(base + readBigEndian(fdt->structureOffset));
  auto end = at + readBigEndian(fdt->structureSize) / sizeof(uint32_t);
  auto strings = reinterpret_cast<const char *>(base + readBigEndian(fdt->stringsOffset));

  DevicetreeNode nodes[kMaxNodeDepth];
  unsigned depth = 0;
  while (at < end) {
    switch (readBigEndian(*at++)) {
    case kFdtBeginNode: {
      auto name = reinterpret_cast<const char *>(at);

      // The name is NUL terminated and padded to a cell.
      at += (__builtin_strlen(name) + sizeof(uint32_t)) / sizeof(uint32_t);
      if (depth < kMaxNodeDepth) {
        auto &node = nodes[depth];
        node.strings_ = strings;
        node.name_ = name;
        node.parent_ = depth ? &nodes[depth - 1] : nullptr;
        node.properties_ = at;
        if (visit(static_cast<const DevicetreeNode &>(node))) {
          return true;
        }
      }
      ++depth;
      break;
    }
    case kFdtEndNode:
      --depth;
      break;
    case kFdtProperty:
      at += 2 + (readBigEndian(at[0]) + sizeof(uint32_t) - 1) / sizeof(uint32_t);
      break;
    case kFdtNop:
      break;
    default:
      return false;
    }
  }

  return false;
}

// Calls `visit` with the first node that is enabled and compatible with `compatible`, and returns
// whether there is one.
template <typename Visit>
bool withCompatible(const FdtHeader *fdt, const char *compatible, Visit &&visit) {
  return forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.compatible(compatible) || !node.enabled()) {
      return false;
    }
    visit(node);
    return true;
  });
}

// Calls `found` with each of a PCI host bridge's memory windows: its physical address, its size and
// what the devices behind it call that address. Not its I/O ports, which programs have no way to
// reach. The first cell of a child address has a top byte that says which a window is: I/O (1),
// 32-bit memory (2) or 64-bit memory (3).
template <typename Found> void forEachPciWindow(const DevicetreeNode &host, Found &&found) {
  constexpr uint32_t kChildCells = 3;
  if (!host.parent() || (host.cell("#address-cells", 2) != kChildCells)) {
    return;
  }

  auto windows = host.property("ranges");
  auto parentCells = host.parent()->cell("#address-cells", 2);
  auto sizeCells = host.cell("#size-cells", 1);
  auto stride = kChildCells + parentCells + sizeCells;
  for (uint32_t at = 0; at + stride <= windows.cells(); at += stride) {
    auto space = (windows.cell(at) >> 24) & 3;
    auto size = windows.number(at + kChildCells + parentCells, sizeCells);
    auto address = windows.number(at + kChildCells, parentCells);
    if (((space == 2) || (space == 3)) && size && host.reach(address, size)) {
      found(address, size, windows.number(at + 1, 2));
    }
  }
}

// An interrupt as the kernel numbers it (<desktop/interrupt_lines.h>), and how the line signals.
struct DevicetreeInterrupt {
  unsigned line = 0;
  bool level = false;
  bool activeLow = false;
};

// Reads the interrupts nodes are wired to. Of those that go to an interrupt controller the kernel
// drives itself, that is: one that goes to a GPIO controller, say, is for that controller's driver
// to describe.
class DevicetreeInterrupts {
public:
  explicit DevicetreeInterrupts(const FdtHeader *fdt) : fdt_(fdt) {}

  // Calls `found` with each interrupt of the node and its place in the node's own list, which
  // interrupt-names follows, skipping those that go elsewhere.
  template <typename Found> void forEach(const DevicetreeNode &node, Found &&found) {
    if (auto extended = node.property("interrupts-extended")) {
      uint32_t index = 0;
      for (uint32_t at = 0; at < extended.cells(); ++index) {
        // An entry may name no controller, to keep the places of those after it.
        auto phandle = extended.cell(at++);
        if (!phandle) {
          continue;
        }
        if (!select(phandle)) {
          return;
        }
        DevicetreeInterrupt interrupt;
        if (decode(extended, at, interrupt)) {
          found(index, interrupt);
        }
        at += cells_;
      }
      return;
    }

    auto wired = node.property("interrupts");
    if (!wired || !select(parentOf(node))) {
      return;
    }
    for (uint32_t index = 0; (index + 1) * cells_ <= wired.cells(); ++index) {
      DevicetreeInterrupt interrupt;
      if (decode(wired, index * cells_, interrupt)) {
        found(index, interrupt);
      }
    }
  }

  // Reads a property of a controller, its first interrupt and how many there are from there, as a
  // Mac's PCI host has them in msi-ranges. False if the node has none the kernel can take.
  bool range(const DevicetreeNode &node, const char *name, DevicetreeInterrupt &first,
             uint32_t &count);

private:
  enum class Kind { kOther, kGic, kAic };

  // The phandle of the controller a node's `interrupts` go to: the nearest interrupt-parent.
  static uint32_t parentOf(const DevicetreeNode &node);

  // Makes `phandle` the controller specifiers are read as. False if the tree has no such node, or
  // it does not say how long a specifier is.
  bool select(uint32_t phandle);
  bool decode(const DevicetreeProperty &property, uint32_t at,
              DevicetreeInterrupt &interrupt) const;

  const FdtHeader *fdt_;

  // The controller selected last, since most nodes' is the same one.
  uint32_t phandle_ = 0;
  uint32_t cells_ = 0;
  Kind kind_ = Kind::kOther;
};
} // namespace desktop
