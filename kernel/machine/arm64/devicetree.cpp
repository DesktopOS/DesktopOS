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

namespace desktop::kernel::boot {
namespace {
constexpr uint32_t kFdtMagic = 0xd00dfeed;

// Bounds on the header's totalsize. The upper one is the arm64 boot protocol's. QEMU pads the virt
// board's tree to a full megabyte and reports that, well above the few tens of kilobytes the tree
// needs.
constexpr uint32_t kMinimumSize = sizeof(FdtHeader);
constexpr uint32_t kMaximumSize = 0x200000;

// Keeps a range that fits in the caller's array, and counts it either way.
void collect(MemoryRange range, MemoryRange *ranges, size_t capacity, size_t &found) {
  if (found < capacity) {
    ranges[found] = range;
  }
  ++found;
}

// The string at `index` of a list such as interrupt-names, which has one for each interrupt in the
// same order, or an empty one if it has no such string.
const char *nameAt(const DevicetreeProperty &names, uint32_t index) {
  auto name = names ? names.next(nullptr) : nullptr;
  for (; name && index; --index) {
    name = names.next(name);
  }
  return name ? name : "";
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

// Calls `visit` with each bank of RAM. A node is a memory node if its device_type says so, which is
// the test the specification defines, rather than the conventional memory@address name. One reg can
// describe several banks.
template <typename Visit> void forEachBank(const FdtHeader *fdt, Visit &&visit) {
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!strcmp(node.property("device_type").text(), "memory") && node.enabled()) {
      MemoryRange bank{};
      for (uint32_t i = 0; node.registers(i, bank.start, bank.size); ++i) {
        visit(bank);
      }
    }
    return false;
  });
}

// The simple-framebuffer binding's formats that boot loaders use, m1n1 the first three.
struct PixelFormat {
  const char *name;
  uint32_t bytes;
  uint32_t red;
  uint32_t green;
  uint32_t blue;
  uint32_t reserved;
};
constexpr PixelFormat kPixelFormats[] = {
    {"x2r10g10b10", 4, 0x3ff00000, 0x000ffc00, 0x000003ff, 0xc0000000},
    {"x8r8g8b8", 4, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000},
    {"r5g6b5", 2, 0xf800, 0x07e0, 0x001f, 0},
    {"a8r8g8b8", 4, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000},
};

// What a node says of a screen's pixels. False if it is not a framebuffer the kernel can draw on.
bool describesFramebuffer(const FdtHeader *fdt, const DevicetreeNode &node, MemoryRange &memory,
                          FramebufferLayout &layout) {
  if (!node.compatible("simple-framebuffer") || !node.enabled() ||
      !node.registers(0, memory.start, memory.size)) {
    return false;
  }

  auto format = std::find_if(std::begin(kPixelFormats), std::end(kPixelFormats),
                             [&](const PixelFormat &candidate) {
                               return !strcmp(node.property("format").text(), candidate.name);
                             });
  if (format == std::end(kPixelFormats)) {
    return false;
  }
  layout = {
      node.cell("width", 0), node.cell("height", 0), node.cell("stride", 0), format->bytes,
      format->red,           format->green,          format->blue,           format->reserved};

  // The kernel maps RAM write-back, and another mapping of the same memory would have to agree, so
  // the screen's cannot be RAM the tree gives the kernel. m1n1 leaves it out.
  auto usable = layout.valid(memory.size);
  forEachBank(fdt, [&](const MemoryRange &bank) {
    if ((memory.start < bank.start + bank.size) && (bank.start < memory.start + memory.size)) {
      usable = false;
    }
  });
  return usable;
}

// How much of `path` comes before its options.
size_t pathLength(const char *path) {
  size_t length = 0;
  while (path[length] && (path[length] != ':')) {
    ++length;
  }
  return length;
}

// Calls `visit` with the node `path` names, and returns whether there is one. The path may be an
// alias, which /aliases gives the path of, and may have options after a colon, as stdout-path does.
template <typename Visit> bool withPath(const FdtHeader *fdt, const char *path, Visit &&visit) {
  auto length = pathLength(path);
  if (*path != '/') {
    const char *aliased = nullptr;
    forEachNode(fdt, [&](const DevicetreeNode &node) {
      if (!node.isAt("/aliases", 8)) {
        return false;
      }

      // An alias is a short name; one that is not matches nothing.
      char name[32];
      if (length < sizeof(name)) {
        memcpy(name, path, length);
        name[length] = 0;
        aliased = node.property(name).text();
      }
      return true;
    });
    if (!aliased || (*aliased != '/')) {
      return false;
    }
    path = aliased;
    length = pathLength(path);
  }

  return forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.isAt(path, length)) {
      return false;
    }
    visit(node);
    return true;
  });
}

// The /chosen property `name`, or none.
DevicetreeProperty chosen(const FdtHeader *fdt, const char *name) {
  DevicetreeProperty found;
  withPath(fdt, "/chosen", [&](const DevicetreeNode &node) { found = node.property(name); });
  return found;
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

bool devicetreeConsole(const FdtHeader *fdt, ConsoleDescription &console) {
  auto path = chosen(fdt, "stdout-path").text();
  if (!*path) {
    return false;
  }

  withPath(fdt, path, [&](const DevicetreeNode &node) {
    uint64_t address = 0;
    uint64_t size = 0;
    if (!node.registers(0, address, size)) {
      return;
    }
    if (node.compatible("arm,pl011")) {
      console.kind = ConsoleKind::kPl011;
    } else if (node.compatible("apple,s5l-uart")) {
      console.kind = ConsoleKind::kS5l;
    }
    console.registers = address;
  });
  return console.kind != ConsoleKind::kNone;
}

bool devicetreeFramebuffer(const FdtHeader *fdt, MemoryRange &memory, FramebufferLayout &layout) {
  return forEachNode(fdt, [&](const DevicetreeNode &node) {
    return describesFramebuffer(fdt, node, memory, layout);
  });
}

size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  size_t found = 0;
  forEachBank(fdt, [&](const MemoryRange &bank) { collect(bank, ranges, capacity, found); });
  return found;
}

// The affinities are what PSCI and interrupt routing name processors by.
size_t devicetreeProcessors(const FdtHeader *fdt, ProcessorDescription *processors,
                            size_t capacity) {
  size_t found = 0;
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (strcmp(node.property("device_type").text(), "cpu") != 0) {
      return false;
    }

    ProcessorDescription processor;
    uint64_t none = 0;
    if (!node.range(0, processor.affinity, none)) {
      return false;
    }
    if (node.property("enable-method").contains("spin-table")) {
      auto release = node.property("cpu-release-addr");
      processor.releaseAddress = release.number(0, release.cells());
    }

    if (found < capacity) {
      processors[found] = processor;
    }
    ++found;
    return false;
  });
  return found;
}

// Neither half is assumed. The conduit is hvc when PSCI is implemented by a hypervisor above this
// kernel, or smc when it is the secure world, and the wrong one causes an exception rather than an
// error. The binding also gives the function ID, so a board using the 32-bit calling convention
// supplies its own number and this uses it.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn) {
  bool found = false;
  withPath(fdt, "/psci", [&](const DevicetreeNode &node) {
    auto method = node.property("method");
    if (!method) {
      return;
    }
    hypervisorCall = !strcmp(method.text(), "hvc");
    cpuOn = node.cell("cpu_on", cpuOn);
    found = true;
  });
  return found;
}

// Each end is one cell or two.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range) {
  auto start = chosen(fdt, "linux,initrd-start");
  auto end = chosen(fdt, "linux,initrd-end");
  auto from = start ? start.number(0, start.cells()) : 0;
  auto to = end ? end.number(0, end.cells()) : 0;
  if (!from || (to <= from)) {
    return false;
  }

  *range = {from, to - from};
  return true;
}

bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length) {
  auto found = chosen(fdt, "bootargs");
  text = reinterpret_cast<const char *>(found.bytes());
  length = found.length();
  return static_cast<bool>(found);
}

bool devicetreeRandomSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length) {
  auto found = chosen(fdt, "rng-seed");
  seed = found.bytes();
  length = found.length();
  return length;
}

bool devicetreeLayoutSeed(const FdtHeader *fdt, const uint8_t *&seed, size_t &length) {
  auto found = chosen(fdt, "kaslr-seed");
  seed = found.bytes();
  length = found.length();
  return length;
}

// The header's memory reservation block, address and length pairs ending with a pair of zeroes,
// where a boot loader lists itself, the devicetree and the ramdisk. Then the nodes under
// /reserved-memory, which hold what devices and their firmware use, such as a scanout. A node with
// no reg asks the system to choose a place for it, which nothing here does. One marked no-map is
// reserved like the rest, but the direct map covers it.
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  size_t found = 0;
  auto block = reinterpret_cast<const uint32_t *>(reinterpret_cast<const uint8_t *>(fdt) +
                                                  readBigEndian(fdt->reservedMemoryOffset));
  for (;; block += 4) {
    DevicetreeProperty entry(block, 4 * sizeof(uint32_t));
    MemoryRange range = {entry.number(0, 2), entry.number(2, 2)};
    if (!range.start && !range.size) {
      break;
    }
    collect(range, ranges, capacity, found);
  }

  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (node.parent() && node.parent()->isAt("/reserved-memory", 16) && node.enabled()) {
      MemoryRange range{};
      for (uint32_t i = 0; node.range(i, range.start, range.size); ++i) {
        collect(range, ranges, capacity, found);
      }
    }
    return false;
  });
  return found;
}

size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity) {
  size_t found = 0;
  withCompatible(fdt, compatible, [&](const DevicetreeNode &node) {
    MemoryRange window{};
    for (uint32_t i = 0; node.registers(i, window.start, window.size); ++i) {
      collect(window, ranges, capacity, found);
    }
  });
  return found;
}

// Without interrupt-names, the binding's order is the secure physical timer, the non-secure
// physical one, the virtual one and the hypervisor's. Apple's trees name theirs, and have no secure
// one.
bool devicetreeTimer(const FdtHeader *fdt, bool physical, unsigned &interrupt) {
  auto found = false;
  withCompatible(fdt, "arm,armv8-timer", [&](const DevicetreeNode &node) {
    auto names = node.property("interrupt-names");
    DevicetreeInterrupts(fdt).forEach(node, [&](uint32_t index, const DevicetreeInterrupt &each) {
      if (names ? !strcmp(nameAt(names, index), physical ? "phys" : "virt")
                : (index == (physical ? 1 : 2))) {
        interrupt = each.line;
        found = true;
      }
    });
  });
  return found;
}

size_t devicetreePciWindows(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  size_t found = 0;
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!strcmp(node.property("device_type").text(), "pci") && node.enabled()) {
      forEachPciWindow(node, [&](uint64_t start, uint64_t size, uint64_t) {
        collect({start, size}, ranges, capacity, found);
      });
    }
    return false;
  });
  return found;
}

// The PCI host's msi-map says which controller its functions' messages go to, and is kept as a
// range rather than expanded into 65,536 entries. A guest whose interrupt controller is emulated by
// a hypervisor has a GICv2m frame because there is no ITS to give it.
bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description) {
  // Requester base, controller phandle, controller specifier and length.
  constexpr uint32_t kEntryCells = 4;

  return forEachNode(fdt, [&](const DevicetreeNode &host) {
    auto map = host.property("msi-map");
    if (!map || !host.enabled()) {
      return false;
    }

    for (uint32_t at = 0; at + kEntryCells <= map.cells(); at += kEntryCells) {
      auto count = map.cell(at + 3);
      if (!count) {
        continue;
      }

      auto usable = forEachNode(fdt, [&](const DevicetreeNode &node) {
        if (node.phandle() != map.cell(at + 1)) {
          return false;
        }
        if (node.compatible("arm,gic-v3-its")) {
          description.kind = MessageInterruptKind::kIts;
        } else if (node.compatible("arm,gic-v2m-frame")) {
          description.kind = MessageInterruptKind::kV2m;
        }
        return (description.kind != MessageInterruptKind::kNone) &&
               node.registers(0, description.registers.start, description.registers.size);
      });
      if (usable) {
        description.requesterBase = map.cell(at);
        description.deviceBase = map.cell(at + 2);
        description.requesterCount = count;
        description.requesterMask = host.cell("msi-map-mask", 0xffffffffu);
        return true;
      }
      description.kind = MessageInterruptKind::kNone;
    }
    return false;
  });
}

// QEMU's virt board has one unit in front of PCIe only; a platform device behind a unit would name
// it in an iommus property, which nothing reads yet.
bool devicetreeIommus(const FdtHeader *fdt, IommuDescription &description) {
  DevicetreeInterrupts interrupts(fdt);
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.compatible("arm,smmu-v3") || !node.enabled()) {
      return false;
    }

    SmmuDescription unit;
    if (!node.registers(0, unit.registers.start, unit.registers.size)) {
      DbgPrintf("%s has no registers; leaving it out", node.name());
      return false;
    }
    if (description.unitCount == IommuDescription::kMaxUnits) {
      DbgPrintf("%s is beyond the %zu SMMUv3 units the kernel keeps; leaving it out", node.name(),
                IommuDescription::kMaxUnits);
      return false;
    }

    unit.phandle = node.phandle();
    unit.coherent = static_cast<bool>(node.property("dma-coherent"));

    auto names = node.property("interrupt-names");
    interrupts.forEach(node, [&](uint32_t index, const DevicetreeInterrupt &interrupt) {
      auto name = nameAt(names, index);
      if (!strcmp(name, "eventq")) {
        unit.eventInterrupt = interrupt.line;
      } else if (!strcmp(name, "priq")) {
        unit.priInterrupt = interrupt.line;
      } else if (!strcmp(name, "cmdq-sync")) {
        unit.syncInterrupt = interrupt.line;
      } else if (!strcmp(name, "gerror")) {
        unit.errorInterrupt = interrupt.line;
      } else if (!strcmp(name, "combined")) {
        unit.combinedInterrupt = interrupt.line;
      }
    });
    description.units[description.unitCount++] = unit;
    return false;
  });

  if (!description.unitCount) {
    return false;
  }

  // iommu-map entries: requester base, unit phandle, one cell of stream base (an SMMUv3's
  // #iommu-cells), count.
  constexpr uint32_t kMapCells = 4;
  forEachNode(fdt, [&](const DevicetreeNode &host) {
    auto map = host.property("iommu-map");
    if (!map || !host.enabled()) {
      return false;
    }

    forEachPciWindow(host, [&](uint64_t, uint64_t size, uint64_t bus) {
      collect({bus, size}, description.windows, std::size(description.windows),
              description.windowCount);
    });

    description.requesterMask = host.cell("iommu-map-mask", 0xffffffffu);
    for (uint32_t at = 0; at + kMapCells <= map.cells(); at += kMapCells) {
      SmmuStreams streams;
      streams.requesterBase = map.cell(at);
      auto phandle = map.cell(at + 1);
      streams.streamBase = map.cell(at + 2);
      streams.count = map.cell(at + 3);

      auto end = description.units + description.unitCount;
      auto unit = std::find_if(description.units, end, [&](const SmmuDescription &candidate) {
        return candidate.phandle == phandle;
      });
      if (unit == end) {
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

    // One PCI host's map is all there is room for.
    return true;
  });

  return true;
}

// Every node with a compatible property is a device, with that list as its dt: identifiers in the
// order the tree has them, except the root, which describes the machine, and the IOMMUs, since the
// kernel drives those and whoever could map one's registers could turn translation off (see
// kernel/iommu.md). A node whose reg is not a physical address (DevicetreeNode::reach) is left to
// the driver of the bus it is on, so that no bus's own addresses are mapped as though they were
// memory's.
size_t devicetreeDevices(const FdtHeader *fdt, DeviceTableBuilder &builder) {
  DevicetreeInterrupts interrupts(fdt);
  size_t found = 0;
  size_t unreachable = 0;

  forEachNode(fdt, [&](const DevicetreeNode &node) {
    auto compatible = node.property("compatible");
    if (!node.parent() || !compatible || !node.enabled() || node.compatible("arm,smmu-v3")) {
      return false;
    }

    DeviceTableEntry device;
    device.name = node.name();
    for (auto entry = compatible.next(nullptr); entry; entry = compatible.next(entry)) {
      if (*entry) {
        device.identifier(std::string("dt:") + entry);
      }
    }
    if (!device.describesDevice()) {
      return false;
    }

    uint64_t address = 0;
    uint64_t size = 0;
    for (uint32_t i = 0; node.range(i, address, size); ++i) {
      if (!node.reach(address, size)) {
        ++unreachable;
        return false;
      }
      device.reg(address, size);
    }

    // A screen the boot loader lit is the same device it is on a PC.
    MemoryRange pixels;
    FramebufferLayout layout;
    if (describesFramebuffer(fdt, node, pixels, layout)) {
      device.identifier("firmware:framebuffer");
      device.framebuffer = layout;
    }

    // A PCI host bridge's ranges are both its resource apertures and its address translation.
    if (node.compatible("pci-host-ecam-generic")) {
      forEachPciWindow(node, [&](uint64_t start, uint64_t length, uint64_t bus) {
        device.reg(start, length, bus);
      });
    }

    interrupts.forEach(node, [&](uint32_t, const DevicetreeInterrupt &interrupt) {
      device.interrupt(interrupt.line, (interrupt.level ? kInterruptLevel : 0) |
                                           (interrupt.activeLow ? kInterruptActiveLow : 0));
    });

    builder.add(device);
    ++found;
    return false;
  });

  if (unreachable) {
    DbgPrintf("%zu more are on buses their own drivers have to reach", unreachable);
  }
  return found;
}
} // namespace desktop::kernel::boot
