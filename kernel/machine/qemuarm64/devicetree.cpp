/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devicetree
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <algorithm>
#include <arch/interrupt_controller.h>

namespace desktop::kernel::boot {
namespace {
constexpr uint32_t kFdtMagic = 0xd00dfeed;

// Bounds on the header's totalsize. The upper one is the arm64 boot protocol's. QEMU pads the virt
// board's tree to a full megabyte and reports that, well above the few tens of kilobytes the tree
// needs.
constexpr uint32_t kMinimumSize = sizeof(FdtHeader);
constexpr uint32_t kMaximumSize = 0x200000;

// Flattened devicetrees are big-endian on every machine.
uint32_t readBigEndian(uint32_t value) { return __builtin_bswap32(value); }

// Structure block tokens.
constexpr uint32_t kTokenBeginNode = 1;
constexpr uint32_t kTokenEndNode = 2;
constexpr uint32_t kTokenProperty = 3;
constexpr uint32_t kTokenNop = 4;
constexpr uint32_t kTokenEnd = 9;

// A property value is a run of 32-bit big-endian cells, and an address or length takes as many
// cells as the parent's #address-cells or #size-cells says. Read one cell at a time rather than as
// a 64-bit value, since values are only four-byte aligned and the count can be one.
uint64_t readCells(const uint32_t *&cells, uint32_t count) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    value = (value << 32) | readBigEndian(*cells++);
  }

  return value;
}

// Walks the structure block, calling visit() for every property with its node's depth (the root is
// 1), the node's name, the property's name and its value. enter() and leave() bracket each node so
// the caller can combine a node's properties; a memory node, for example, is identified by one
// property and described by another, in whatever order the writer chose.
template <class Enter, class Visit, class Leave>
void walk(const FdtHeader *fdt, Enter &&enter, Visit &&visit, Leave &&leave) {
  auto base = reinterpret_cast<const uint8_t *>(fdt);
  auto structure = reinterpret_cast<const uint32_t *>(base + readBigEndian(fdt->structureOffset));
  auto end = structure + readBigEndian(fdt->structureSize) / sizeof(uint32_t);
  auto strings = reinterpret_cast<const char *>(base + readBigEndian(fdt->stringsOffset));

  const char *node = "";
  unsigned depth = 0;

  while (structure < end) {
    switch (readBigEndian(*structure++)) {
    case kTokenBeginNode: {
      node = reinterpret_cast<const char *>(structure);

      // The name is NUL terminated and padded to a four-byte boundary.
      structure += (strlen(node) + 4) / sizeof(uint32_t);
      enter(++depth, node);
      break;
    }

    case kTokenEndNode:
      leave(depth--, node);
      break;

    case kTokenProperty: {
      auto length = readBigEndian(structure[0]);
      auto name = strings + readBigEndian(structure[1]);
      auto value = structure + 2;
      structure = value + (length + 3) / sizeof(uint32_t);
      visit(depth, node, name, value, length);
      break;
    }

    case kTokenNop:
      break;

    case kTokenEnd:
    default:
      return;
    }
  }
}
} // namespace

// The header is mapped first, since it says how much more there is, and no more is mapped than
// that: what follows the blob may not be RAM. The boot protocol aligns it to eight bytes, and a
// boot loader that passes none leaves zero.
const FdtHeader *mapDevicetree(physaddr_t physical) {
  if (!physical || (physical % 8)) {
    return nullptr;
  }

  auto header = static_cast<const FdtHeader *>(mapBootMemory(physical, sizeof(FdtHeader)));
  if (readBigEndian(header->magic) != kFdtMagic) {
    return nullptr;
  }

  auto size = readBigEndian(header->totalSize);
  if ((size < kMinimumSize) || (size > kMaximumSize)) {
    return nullptr;
  }

  return static_cast<const FdtHeader *>(mapBootMemory(physical, size));
}

// Reads the /memory nodes. A node is a memory node if its device_type says so, which is the test
// the specification defines (not the conventional memory@address name). Since the two relevant
// properties can arrive in either order, reg is saved and decoded when the node closes.
//
// #address-cells and #size-cells come from the root, whose properties the specification requires to
// precede its subnodes, so one pass suffices. The defaults are the specification's.
size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  uint32_t addressCells = 2;
  uint32_t sizeCells = 1;

  const uint32_t *reg = nullptr;
  uint32_t regLength = 0;
  bool isMemory = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          reg = nullptr;
          regLength = 0;
          isMemory = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth == 1) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          } else if (!strcmp(name, "#size-cells")) {
            sizeCells = readBigEndian(*value);
          }
        } else if (depth == 2) {
          if (!strcmp(name, "device_type")) {
            isMemory = length && !strcmp(reinterpret_cast<const char *>(value), "memory");
          } else if (!strcmp(name, "reg")) {
            reg = value;
            regLength = length;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !isMemory || !reg) {
          return;
        }

        // One reg value can describe several banks as repeated address and length pairs.
        auto stride = addressCells + sizeCells;
        auto cellCount = regLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
          auto cells = reg + offset;
          auto start = readCells(cells, addressCells);
          auto size = readCells(cells, sizeCells);

          if (found < capacity) {
            ranges[found] = {start, size};
          }

          ++found;
        }
      });

  return found;
}

// Reads CPU affinities from /cpus nodes with device_type = cpu, excluding cpu-map.
// Decode reg using /cpus #address-cells (default 2). These affinities are used by
// PSCI and interrupt routing.
size_t devicetreeProcessors(const FdtHeader *fdt, uint64_t *affinities, size_t capacity) {
  uint32_t addressCells = 2;

  const uint32_t *reg = nullptr;
  bool isProcessor = false;
  bool inProcessors = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *node) {
        if (depth == 2) {
          inProcessors = !strcmp(node, "cpus");
        } else if (depth == 3) {
          reg = nullptr;
          isProcessor = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth == 2) && inProcessors) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          }
        } else if ((depth == 3) && inProcessors) {
          if (!strcmp(name, "device_type")) {
            isProcessor = length && !strcmp(reinterpret_cast<const char *>(value), "cpu");
          } else if (!strcmp(name, "reg")) {
            reg = value;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 3) || !inProcessors || !isProcessor || !reg) {
          return;
        }

        auto cells = reg;
        if (found < capacity) {
          affinities[found] = readCells(cells, addressCells);
        }

        ++found;
      });

  return found;
}

// Reads how to reach the PSCI firmware that starts processors, and the CPU_ON function ID.
//
// Neither is assumed. The conduit is hvc when PSCI is implemented by a hypervisor above this
// kernel, or smc when it is the secure world, and the wrong one causes an exception rather than an
// error. The binding also gives the function ID, so a board using the 32-bit calling convention
// supplies its own number and this uses it.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn) {
  bool found = false;
  bool inPsci = false;

  walk(
      fdt,
      [&](unsigned depth, const char *node) { inPsci = (depth == 2) && !strcmp(node, "psci"); },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth != 2) || !inPsci) {
          return;
        }

        if (!strcmp(name, "method")) {
          hypervisorCall = length && !strcmp(reinterpret_cast<const char *>(value), "hvc");
          found = true;
        } else if (!strcmp(name, "cpu_on")) {
          cpuOn = readBigEndian(*value);
        }
      },
      [&](unsigned, const char *) {});

  return found;
}

// Reads the initrd range from /chosen/linux,initrd-start and linux,initrd-end.
// Accepts one- or two-cell values. Returns false if no ramdisk is described.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range) {
  uint64_t start = 0;
  uint64_t end = 0;

  walk(
      fdt, [](unsigned, const char *) {},
      [&](unsigned depth, const char *node, const char *name, const uint32_t *value,
          uint32_t length) {
        if ((depth != 2) || strcmp(node, "chosen") != 0 || ((length != 4) && (length != 8))) {
          return;
        }

        auto cells = value;
        auto address = readCells(cells, length / sizeof(uint32_t));

        if (!strcmp(name, "linux,initrd-start")) {
          start = address;
        } else if (!strcmp(name, "linux,initrd-end")) {
          end = address;
        }
      },
      [](unsigned, const char *) {});

  if (!start || (end <= start)) {
    return false;
  }

  *range = {start, end - start};
  return true;
}

// The boot command line from /chosen, where every devicetree firmware puts it (QEMU writes -append
// there, the Pi firmware writes cmdline.txt). The counterpart of the file the PC's EFI loader reads
// from the boot volume.
//
// The result points into the blob and is not necessarily terminated, so its length is returned too.
// The caller must copy it, since the tree may not stay mapped.
namespace {
// The value of the /chosen property `wanted`, pointing into the blob. False if there is none.
bool chosenProperty(const FdtHeader *fdt, const char *wanted, const uint8_t *&found,
                    size_t &length) {
  found = nullptr;
  length = 0;

  walk(
      fdt, [](unsigned, const char *) {},
      [&](unsigned depth, const char *node, const char *name, const uint32_t *value,
          uint32_t valueLength) {
        if ((depth != 2) || strcmp(node, "chosen") || strcmp(name, wanted)) {
          return;
        }

        found = reinterpret_cast<const uint8_t *>(value);
        length = valueLength;
      },
      [](unsigned, const char *) {});

  return found;
}
} // namespace

bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length) {
  const uint8_t *found;
  if (!chosenProperty(fdt, "bootargs", found, length)) {
    return false;
  }

  text = reinterpret_cast<const char *>(found);
  return true;
}

bool devicetreeRandomSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length) {
  return chosenProperty(fdt, "rng-seed", seed, length) && length;
}

bool devicetreeLayoutSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length) {
  return chosenProperty(fdt, "kaslr-seed", seed, length) && length;
}

namespace {
// The memory reservation block: address and length pairs terminated by a pair of zeroes. It sits
// outside the structure block, so it is read directly. A boot loader lists itself, the devicetree
// and the ramdisk here.
size_t reservationBlock(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  auto base = reinterpret_cast<const uint8_t *>(fdt);
  auto entry = reinterpret_cast<const uint32_t *>(base + readBigEndian(fdt->reservedMemoryOffset));
  size_t found = 0;

  for (;;) {
    auto cells = entry;
    auto start = readCells(cells, 2);
    auto size = readCells(cells, 2);
    entry += 4;

    if (!start && !size) {
      return found;
    }

    if (found < capacity) {
      ranges[found] = {start, size};
    }

    ++found;
  }
}
} // namespace

// The block, then the nodes under /reserved-memory, which hold what devices and their firmware use,
// such as a scanout. A node with no reg asks the system to choose a place for it, which nothing
// here does. One marked no-map is reserved like the rest, but the direct map covers it.
//
// The node's own cell counts apply to its children, and the specification requires a node's
// properties to precede its subnodes.
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  auto found = reservationBlock(fdt, ranges, capacity);

  uint32_t addressCells = 2;
  uint32_t sizeCells = 1;
  const uint32_t *reg = nullptr;
  uint32_t regLength = 0;
  bool inReservations = false;
  bool disabled = false;

  walk(
      fdt,
      [&](unsigned depth, const char *node) {
        if (depth == 2) {
          inReservations = !strcmp(node, "reserved-memory");
        } else if (depth == 3) {
          reg = nullptr;
          disabled = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth == 2) && inReservations) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          } else if (!strcmp(name, "#size-cells")) {
            sizeCells = readBigEndian(*value);
          }
        } else if ((depth == 3) && inReservations) {
          if (!strcmp(name, "reg")) {
            reg = value;
            regLength = length;
          } else if (!strcmp(name, "status")) {
            disabled = length && !strcmp(reinterpret_cast<const char *>(value), "disabled");
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 3) || !inReservations || disabled || !reg) {
          return;
        }

        auto stride = addressCells + sizeCells;
        auto cellCount = regLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
          auto cells = reg + offset;
          auto start = readCells(cells, addressCells);
          auto size = readCells(cells, sizeCells);

          if (found < capacity) {
            ranges[found] = {start, size};
          }

          ++found;
        }
      });

  return found;
}

// Nodes are matched on their compatible property, a NUL-separated list ordered most specific first,
// so the whole list is searched.
//
// Register windows come from reg, decoded with the parent's cell counts. Only direct children of
// the root are examined, which is where boards put the interrupt controller and timer, so the
// parent is always the root.
size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity) {
  uint32_t addressCells = 2;
  uint32_t sizeCells = 1;

  const uint32_t *reg = nullptr;
  uint32_t regLength = 0;
  bool matched = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          reg = nullptr;
          regLength = 0;
          matched = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth == 1) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          } else if (!strcmp(name, "#size-cells")) {
            sizeCells = readBigEndian(*value);
          }
        } else if ((depth == 2) && !found) {
          if (!strcmp(name, "compatible")) {
            auto entry = reinterpret_cast<const char *>(value);
            auto end = entry + length;
            for (; entry < end; entry += strlen(entry) + 1) {
              if (!strcmp(entry, compatible)) {
                matched = true;
                break;
              }
            }
          } else if (!strcmp(name, "reg")) {
            reg = value;
            regLength = length;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !matched || !reg || found) {
          return;
        }

        auto stride = addressCells + sizeCells;
        auto cellCount = regLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
          auto cells = reg + offset;
          auto start = readCells(cells, addressCells);
          auto size = readCells(cells, sizeCells);

          if (found < capacity) {
            ranges[found] = {start, size};
          }

          ++found;
        }
      });

  return found;
}

// Reads the interrupts property using the GIC binding: three cells each, giving the interrupt kind,
// its number within that kind, and its trigger flags. Private and shared interrupts are numbered
// from the base of their own ranges, which converts devicetree numbers into controller numbers.
//
// Three cells because the controller's #interrupt-cells says so, and this kernel requires a GICv3,
// whose binding fixes it at three.
size_t devicetreeInterrupts(const FdtHeader *fdt, const char *compatible, unsigned *interrupts,
                            size_t capacity) {
  constexpr uint32_t kCells = 3;
  constexpr uint32_t kKindPrivate = 1;

  const uint32_t *property = nullptr;
  uint32_t propertyLength = 0;
  bool matched = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          property = nullptr;
          propertyLength = 0;
          matched = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth != 2) || found) {
          return;
        }

        if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          for (; entry < end; entry += strlen(entry) + 1) {
            if (!strcmp(entry, compatible)) {
              matched = true;
              break;
            }
          }
        } else if (!strcmp(name, "interrupts")) {
          property = value;
          propertyLength = length;
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !matched || !property || found) {
          return;
        }

        auto cellCount = propertyLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + kCells <= cellCount; offset += kCells) {
          auto cells = property + offset;
          auto kind = readBigEndian(cells[0]);
          auto number = readBigEndian(cells[1]);

          if (found < capacity) {
            interrupts[found] = (kind == kKindPrivate) ? kPrivateInterruptBase + number
                                                       : kSharedInterruptBase + number;
          }

          ++found;
        }
      });

  return found;
}

// Finds the message interrupt controller wherever it is nested beneath the GIC, and the PCI host
// bridge whose msi-map refers to it. QEMU places either kind one level below the interrupt
// controller, so the root-only register helper above is not enough. The map is kept as a range
// rather than expanded into 65,536 entries; PCI requester IDs are translated when a driver asks for
// a vector.
//
// Both kinds are searched for in one walk. The board decides which one it has: a guest whose
// interrupt controller is emulated by a hypervisor gets a GICv2m frame because there is no ITS to
// give it.
bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description) {
  constexpr unsigned kMaxDepth = 16;

  struct Node {
    uint32_t childAddressCells = 2;
    uint32_t childSizeCells = 1;
    uint32_t parentAddressCells = 2;
    uint32_t parentSizeCells = 1;
    const uint32_t *reg = nullptr;
    uint32_t regLength = 0;
    const uint32_t *msiMap = nullptr;
    uint32_t msiMapLength = 0;
    uint32_t msiMapMask = 0xffffffffu;
    uint32_t phandle = 0;
    MessageInterruptKind kind = MessageInterruptKind::kNone;
  } nodes[kMaxDepth + 1];

  uint32_t controllerPhandle[3] = {};
  MemoryRange controllerRegisters[3];

  // One PCI host is sufficient for the supported virt machine. Remember its map until the whole
  // tree has been walked because the host and ITS may occur in either order.
  const uint32_t *map = nullptr;
  uint32_t mapLength = 0;
  uint32_t mapMask = 0xffffffffu;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth > kMaxDepth) {
          return;
        }

        nodes[depth] = Node();
        if (depth > 1) {
          nodes[depth].parentAddressCells = nodes[depth - 1].childAddressCells;
          nodes[depth].parentSizeCells = nodes[depth - 1].childSizeCells;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        if (!strcmp(name, "#address-cells") && (length >= sizeof(uint32_t))) {
          node.childAddressCells = readBigEndian(*value);
        } else if (!strcmp(name, "#size-cells") && (length >= sizeof(uint32_t))) {
          node.childSizeCells = readBigEndian(*value);
        } else if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          while (entry < end) {
            if (!strcmp(entry, "arm,gic-v3-its")) {
              node.kind = MessageInterruptKind::kIts;
              break;
            }
            if (!strcmp(entry, "arm,gic-v2m-frame")) {
              node.kind = MessageInterruptKind::kV2m;
              break;
            }
            entry += strlen(entry) + 1;
          }
        } else if (!strcmp(name, "reg")) {
          node.reg = value;
          node.regLength = length;
        } else if ((!strcmp(name, "phandle") || !strcmp(name, "linux,phandle")) &&
                   (length >= sizeof(uint32_t))) {
          node.phandle = readBigEndian(*value);
        } else if (!strcmp(name, "msi-map")) {
          node.msiMap = value;
          node.msiMapLength = length;
        } else if (!strcmp(name, "msi-map-mask") && (length >= sizeof(uint32_t))) {
          node.msiMapMask = readBigEndian(*value);
        }
      },
      [&](unsigned depth, const char *) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        if ((node.kind != MessageInterruptKind::kNone) && node.reg && node.phandle) {
          auto stride = node.parentAddressCells + node.parentSizeCells;
          if ((node.regLength / sizeof(uint32_t)) >= stride) {
            auto cells = node.reg;
            auto index = static_cast<unsigned>(node.kind);
            controllerRegisters[index].start = readCells(cells, node.parentAddressCells);
            controllerRegisters[index].size = readCells(cells, node.parentSizeCells);
            controllerPhandle[index] = node.phandle;
          }
        }

        if (node.msiMap && node.msiMapLength) {
          map = node.msiMap;
          mapLength = node.msiMapLength;
          mapMask = node.msiMapMask;
        }
      });

  if (!map) {
    return false;
  }

  // Each standard msi-map entry is requester base, controller phandle, controller specifier and
  // length. Select the entry that points at one of the controllers found above.
  auto cells = map;
  auto end = map + mapLength / sizeof(uint32_t);
  while (cells + 4 <= end) {
    auto requesterBase = readBigEndian(cells[0]);
    auto parent = readBigEndian(cells[1]);
    auto deviceBase = readBigEndian(cells[2]);
    auto count = readBigEndian(cells[3]);
    cells += 4;

    if (!count) {
      continue;
    }

    for (auto kind : {MessageInterruptKind::kIts, MessageInterruptKind::kV2m}) {
      auto index = static_cast<unsigned>(kind);
      if (!controllerPhandle[index] || (parent != controllerPhandle[index])) {
        continue;
      }

      description.kind = kind;
      description.registers = controllerRegisters[index];
      description.requesterBase = requesterBase;
      description.deviceBase = deviceBase;
      description.requesterCount = count;
      description.requesterMask = mapMask;
      return true;
    }
  }

  return false;
}

// Finds every arm,smmu-v3 node wherever it is, and the iommu-map of the PCI host, which may come
// before or after the units it names, so the map is resolved once the walk ends. QEMU's virt board
// puts its one unit below the root and in front of PCIe only; a platform device behind a unit would
// name it in an iommus property, which nothing reads yet.
bool devicetreeIommus(const FdtHeader *fdt, IommuDescription &description) {
  constexpr unsigned kMaxDepth = 16;

  // Three cells per interrupt, as for every node this kernel reads; see devicetreeInterrupts.
  constexpr uint32_t kInterruptCells = 3;
  constexpr uint32_t kKindPrivate = 1;

  // iommu-map entries: requester base, unit phandle, one cell of stream base (an SMMUv3's
  // #iommu-cells), count.
  constexpr uint32_t kMapCells = 4;

  struct Node {
    uint32_t childAddressCells = 2;
    uint32_t childSizeCells = 1;
    uint32_t parentAddressCells = 2;
    uint32_t parentSizeCells = 1;
    bool isSmmu = false;
    bool coherent = false;
    uint32_t phandle = 0;
    const uint32_t *reg = nullptr;
    uint32_t regLength = 0;
    const uint32_t *interrupts = nullptr;
    uint32_t interruptsLength = 0;
    const char *interruptNames = nullptr;
    uint32_t interruptNamesLength = 0;
    const uint32_t *map = nullptr;
    uint32_t mapLength = 0;
    uint32_t mapMask = 0xffffffffu;
  } nodes[kMaxDepth + 1];

  const uint32_t *map = nullptr;
  uint32_t mapLength = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth > kMaxDepth) {
          return;
        }

        nodes[depth] = Node();
        if (depth > 1) {
          nodes[depth].parentAddressCells = nodes[depth - 1].childAddressCells;
          nodes[depth].parentSizeCells = nodes[depth - 1].childSizeCells;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        auto cell = length >= sizeof(uint32_t);
        if (!strcmp(name, "#address-cells") && cell) {
          node.childAddressCells = readBigEndian(*value);
        } else if (!strcmp(name, "#size-cells") && cell) {
          node.childSizeCells = readBigEndian(*value);
        } else if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          for (; entry < end; entry += strlen(entry) + 1) {
            node.isSmmu = node.isSmmu || !strcmp(entry, "arm,smmu-v3");
          }
        } else if (!strcmp(name, "dma-coherent")) {
          node.coherent = true;
        } else if ((!strcmp(name, "phandle") || !strcmp(name, "linux,phandle")) && cell) {
          node.phandle = readBigEndian(*value);
        } else if (!strcmp(name, "reg")) {
          node.reg = value;
          node.regLength = length;
        } else if (!strcmp(name, "interrupts")) {
          node.interrupts = value;
          node.interruptsLength = length;
        } else if (!strcmp(name, "interrupt-names")) {
          node.interruptNames = reinterpret_cast<const char *>(value);
          node.interruptNamesLength = length;
        } else if (!strcmp(name, "iommu-map")) {
          node.map = value;
          node.mapLength = length;
        } else if (!strcmp(name, "iommu-map-mask") && cell) {
          node.mapMask = readBigEndian(*value);
        }
      },
      [&](unsigned depth, const char *name) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        if (node.map && node.mapLength) {
          if (map) {
            DbgPrintf("%s has a second iommu-map; only the first PCI host's is read", name);
          } else {
            map = node.map;
            mapLength = node.mapLength;
            description.requesterMask = node.mapMask;
          }
        }

        if (!node.isSmmu) {
          return;
        }

        auto stride = node.parentAddressCells + node.parentSizeCells;
        if (!node.reg || (node.regLength / sizeof(uint32_t) < stride)) {
          DbgPrintf("%s has no registers; leaving it out", name);
          return;
        }

        if (description.unitCount == IommuDescription::kMaxUnits) {
          DbgPrintf("%s is beyond the %zu SMMUv3 units the kernel keeps; leaving it out", name,
                    IommuDescription::kMaxUnits);
          return;
        }

        auto &unit = description.units[description.unitCount++];
        auto cells = node.reg;
        unit.registers.start = readCells(cells, node.parentAddressCells);
        unit.registers.size = readCells(cells, node.parentSizeCells);
        unit.phandle = node.phandle;
        unit.coherent = node.coherent;

        // interrupt-names lists the interrupts in order, one string for each three cells.
        auto label = node.interruptNames;
        auto labelEnd = label ? label + node.interruptNamesLength : nullptr;
        auto count =
            node.interrupts ? node.interruptsLength / sizeof(uint32_t) / kInterruptCells : 0;
        for (uint32_t i = 0; (i < count) && label && (label < labelEnd);
             ++i, label += strlen(label) + 1) {
          auto entry = node.interrupts + i * kInterruptCells;
          auto number = readBigEndian(entry[1]);
          unsigned interrupt = (readBigEndian(entry[0]) == kKindPrivate)
                                   ? kPrivateInterruptBase + number
                                   : kSharedInterruptBase + number;
          if (!strcmp(label, "eventq")) {
            unit.eventInterrupt = interrupt;
          } else if (!strcmp(label, "priq")) {
            unit.priInterrupt = interrupt;
          } else if (!strcmp(label, "cmdq-sync")) {
            unit.syncInterrupt = interrupt;
          } else if (!strcmp(label, "gerror")) {
            unit.errorInterrupt = interrupt;
          } else if (!strcmp(label, "combined")) {
            unit.combinedInterrupt = interrupt;
          }
        }
      });

  if (!description.unitCount) {
    return false;
  }

  for (auto cells = map, end = map ? map + mapLength / sizeof(uint32_t) : nullptr;
       cells && (cells + kMapCells <= end); cells += kMapCells) {
    SmmuStreams streams;
    streams.requesterBase = readBigEndian(cells[0]);
    auto phandle = readBigEndian(cells[1]);
    streams.streamBase = readBigEndian(cells[2]);
    streams.count = readBigEndian(cells[3]);

    auto unit = std::find_if(description.units, description.units + description.unitCount,
                             [&](const SmmuDescription &unit) { return unit.phandle == phandle; });
    if (unit == description.units + description.unitCount) {
      DbgPrintf("iommu-map names %x, which is not an SMMUv3; its requesters are untranslated",
                phandle);
      continue;
    }

    if (description.streamCount == IommuDescription::kMaxStreams) {
      DbgPrintf("iommu-map has more than %zu entries; leaving the rest out",
                IommuDescription::kMaxStreams);
      break;
    }

    streams.unit = static_cast<size_t>(unit - description.units);
    description.streams[description.streamCount++] = streams;
  }

  return true;
}

// Publish compatible nodes with ordered dt: identifiers, except the SMMUs the kernel drives.
// Register addresses are exposed below the root, through buses with identity ranges, and through
// one simple-bus whose ranges move them, as QEMU's virt board puts the devices of its platform bus
// (a TPM among them) at offsets in a window of its own. A simple-bus only forwards addresses, so
// its windows translate a child's reg exactly; a child that falls outside every window is left out.
// Children of other translating buses are left to their bus drivers so bus-relative addresses
// cannot become physical mappings.
size_t devicetreeDevices(const FdtHeader *fdt, DeviceTableBuilder &builder) {
  // Deeper than any tree these boards describe. Deeper nodes are visibly left out; an unbounded
  // walk over a corrupt tree could overflow the kernel stack.
  constexpr unsigned kMaxDepth = 16;

  // More windows than a simple-bus on these boards has; the platform bus has one.
  constexpr size_t kMaxWindows = 4;

  // Three cells because the interrupt controller's #interrupt-cells says so, and the GICv3 binding
  // fixes it at three: interrupt kind, number within that kind, and trigger flags.
  constexpr uint32_t kInterruptCells = 3;
  constexpr uint32_t kKindPrivate = 1;

  // The low four bits of the flags cell, as the GIC binding defines them.
  constexpr uint32_t kTriggerMask = 0xf;
  constexpr uint32_t kEdgeFalling = 2;
  constexpr uint32_t kLevelHigh = 4;
  constexpr uint32_t kLevelLow = 8;

  // Per-depth state. #address-cells and #size-cells are not inherited (each node has its own
  // defaults), so these hold what a node declared for its children; a node's reg is read with its
  // parent's values.
  struct Window {
    uint64_t child = 0;
    uint64_t parent = 0;
    uint64_t size = 0;
  };

  struct Level {
    uint32_t addressCells = 2;
    uint32_t sizeCells = 1;
    bool translatable = false;
    bool emptyRanges = false;

    // Its reg is in its parent's bus addresses, which the parent's windows move.
    bool windowed = false;

    // A simple-bus's ranges as windows from its children's addresses to its own parent's, read when
    // its first child begins, by which point every property of the bus has been read.
    bool windowsRead = false;
    Window windows[kMaxWindows];
    size_t windowCount = 0;
  };

  std::vector<Level> levels(kMaxDepth);
  std::vector<DeviceTableEntry> pending(kMaxDepth);

  // Saved as each node is read and decoded when it closes, since properties arrive in any order and
  // reg cannot be decoded before the cell counts are known.
  std::vector<const uint32_t *> reg(kMaxDepth, nullptr);
  std::vector<uint32_t> regLength(kMaxDepth, 0);
  std::vector<const uint32_t *> ranges(kMaxDepth, nullptr);
  std::vector<uint32_t> rangesLength(kMaxDepth, 0);
  std::vector<const uint32_t *> interrupts(kMaxDepth, nullptr);
  std::vector<uint32_t> interruptLength(kMaxDepth, 0);
  std::vector<bool> disabled(kMaxDepth, false);

  size_t found = 0;

  // Whether the node at `depth` is a simple-bus with windows, reading them the first time it is
  // asked. One whose ranges do not decode into at most kMaxWindows windows of at most 64-bit
  // addresses has none, so its children are left out.
  auto readWindows = [&](unsigned depth) {
    auto &bus = levels[depth];
    if (bus.windowsRead) {
      return bus.windowCount != 0;
    }
    bus.windowsRead = true;

    const auto &identifiers = pending[depth].identifiers;
    if (std::find(identifiers.begin(), identifiers.end(), "dt:simple-bus") == identifiers.end()) {
      return false;
    }

    auto childCells = bus.addressCells;
    auto parentCells = levels[depth - 1].addressCells;
    auto sizeCells = bus.sizeCells;
    auto stride = childCells + parentCells + sizeCells;
    auto cellCount = rangesLength[depth] / sizeof(uint32_t);
    if (!ranges[depth] || !stride || (cellCount % stride) || (cellCount / stride > kMaxWindows) ||
        (childCells > 2) || (parentCells > 2) || (sizeCells > 2)) {
      DbgPrintf("%s has ranges this cannot read; skipping its children",
                pending[depth].name.c_str());
      return false;
    }

    for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
      auto cells = ranges[depth] + offset;
      Window window;
      window.child = readCells(cells, childCells);
      window.parent = readCells(cells, parentCells);
      window.size = readCells(cells, sizeCells);
      bus.windows[bus.windowCount++] = window;
    }
    return bus.windowCount != 0;
  };

  // Moves a child's register range from its bus's addresses to its parent's, false if no window
  // holds all of it.
  auto translate = [](const Level &bus, uint64_t &start, uint64_t size) {
    for (size_t i = 0; i < bus.windowCount; ++i) {
      const auto &window = bus.windows[i];
      if ((start >= window.child) && (size <= window.size) &&
          (start - window.child <= window.size - size)) {
        start = window.parent + (start - window.child);
        return true;
      }
    }
    return false;
  };

  walk(
      fdt,
      [&](unsigned depth, const char *name) {
        if (depth >= kMaxDepth) {
          return;
        }

        auto &level = levels[depth];
        level = Level();
        level.translatable = (depth == 2);

        // Below a bus whose own addresses need no translation: through empty ranges as they are,
        // and through a simple-bus's windows. A bus behind a window passes nothing further down.
        if ((depth > 2) && levels[depth - 1].translatable && !levels[depth - 1].windowed) {
          if (levels[depth - 1].emptyRanges) {
            level.translatable = true;
          } else if (readWindows(depth - 1)) {
            level.translatable = true;
            level.windowed = true;
          }
        }

        pending[depth].clear();
        pending[depth].name = name;
        reg[depth] = nullptr;
        regLength[depth] = 0;
        ranges[depth] = nullptr;
        rangesLength[depth] = 0;
        interrupts[depth] = nullptr;
        interruptLength[depth] = 0;
        disabled[depth] = false;
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (!depth || (depth >= kMaxDepth)) {
          return;
        }

        if (!strcmp(name, "#address-cells")) {
          levels[depth].addressCells = readBigEndian(*value);
        } else if (!strcmp(name, "#size-cells")) {
          levels[depth].sizeCells = readBigEndian(*value);
        } else if (!strcmp(name, "ranges")) {
          // Empty ranges means the bus passes its children's addresses through unchanged. Non-empty
          // means it translates them, which is not supported here.
          levels[depth].emptyRanges = !length;
          ranges[depth] = value;
          rangesLength[depth] = length;
        } else if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          for (; entry < end; entry += strlen(entry) + 1) {
            if (*entry) {
              pending[depth].identifier(std::string("dt:") + entry);
            }
          }
        } else if (!strcmp(name, "status")) {
          // Anything but okay means the firmware says not to use the device. Absent means in use,
          // so this only ever sets the flag.
          auto text = reinterpret_cast<const char *>(value);
          auto okay = length && (!strcmp(text, "okay") || !strcmp(text, "ok"));
          disabled[depth] = !okay;
        } else if (!strcmp(name, "reg")) {
          reg[depth] = value;
          regLength[depth] = length;
        } else if (!strcmp(name, "interrupts")) {
          interrupts[depth] = value;
          interruptLength[depth] = length;
        }
      },
      [&](unsigned depth, const char *) {
        if (!depth || (depth >= kMaxDepth)) {
          return;
        }

        // The root describes the machine and carries the board's compatible string. It is not a
        // device.
        if (depth == 1) {
          return;
        }

        auto &device = pending[depth];
        if (disabled[depth] || !device.describesDevice()) {
          return;
        }

        // The kernel drives the SMMU itself; whoever could map its registers could turn
        // translation off (see kernel/iommu.md).
        if (std::find(device.identifiers.begin(), device.identifiers.end(), "dt:arm,smmu-v3") !=
            device.identifiers.end()) {
          return;
        }

        if (!levels[depth].translatable) {
          DbgPrintf("%s is behind a translating bus; skipping", device.name.c_str());
          return;
        }

        if (reg[depth]) {
          // The parent's cell counts: a node's own #address-cells describes its children.
          auto addressCells = levels[depth - 1].addressCells;
          auto sizeCells = levels[depth - 1].sizeCells;
          auto stride = addressCells + sizeCells;
          auto cellCount = regLength[depth] / sizeof(uint32_t);

          for (uint32_t offset = 0; stride && (offset + stride <= cellCount); offset += stride) {
            auto cells = reg[depth] + offset;
            auto start = readCells(cells, addressCells);
            auto size = readCells(cells, sizeCells);
            if (levels[depth].windowed && !translate(levels[depth - 1], start, size)) {
              DbgPrintf("%s is outside its bus's windows; skipping", device.name.c_str());
              return;
            }
            device.reg(start, size);
          }
        }

        // A PCI host bridge's ranges are both its resource apertures and its address translation.
        // Keep only memory spaces: programs cannot issue PCI I/O-port transactions, and the first
        // child address cell's top byte identifies I/O (1), 32-bit memory (2), or 64-bit memory
        // (3) in the standard binding.
        if (ranges[depth] &&
            device.identifiers.end() != std::find(device.identifiers.begin(),
                                                  device.identifiers.end(),
                                                  "dt:pci-host-ecam-generic") &&
            (levels[depth].addressCells == 3)) {
          auto childAddressCells = levels[depth].addressCells;
          auto parentAddressCells = levels[depth - 1].addressCells;
          auto sizeCells = levels[depth].sizeCells;
          auto stride = childAddressCells + parentAddressCells + sizeCells;
          auto cellCount = rangesLength[depth] / sizeof(uint32_t);
          for (uint32_t offset = 0; stride && (offset + stride <= cellCount); offset += stride) {
            auto cells = ranges[depth] + offset;
            auto space = (readBigEndian(cells[0]) >> 24) & 3;
            if ((space != 2) && (space != 3)) {
              continue;
            }
            auto busCells = cells + 1;
            auto parentCells = cells + childAddressCells;
            auto extentCells = parentCells + parentAddressCells;
            auto busAddress = readCells(busCells, 2);
            auto address = readCells(parentCells, parentAddressCells);
            auto size = readCells(extentCells, sizeCells);
            if (size) {
              device.reg(address, size, busAddress);
            }
          }
        }

        if (interrupts[depth]) {
          auto cellCount = interruptLength[depth] / sizeof(uint32_t);
          for (uint32_t offset = 0; offset + kInterruptCells <= cellCount;
               offset += kInterruptCells) {
            auto cells = interrupts[depth] + offset;
            auto kind = readBigEndian(cells[0]);
            auto number = readBigEndian(cells[1]);
            auto trigger = readBigEndian(cells[2]) & kTriggerMask;

            uint32_t flags = 0;
            if ((trigger == kLevelHigh) || (trigger == kLevelLow)) {
              flags |= kInterruptLevel;
            }

            if ((trigger == kEdgeFalling) || (trigger == kLevelLow)) {
              flags |= kInterruptActiveLow;
            }

            device.interrupt((kind == kKindPrivate) ? kPrivateInterruptBase + number
                                                    : kSharedInterruptBase + number,
                             flags);
          }
        }

        builder.add(device);
        ++found;
      });

  return found;
}
} // namespace desktop::kernel::boot
