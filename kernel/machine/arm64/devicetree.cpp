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
#include <optional>

namespace desktop::kernel::boot {
namespace {
// The least a header's totalsize may be. QEMU pads the virt board's tree to a full megabyte and
// reports that, well above the few tens of kilobytes the tree needs.
constexpr uint32_t kMinimumSize = sizeof(FdtHeader);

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
  if ((size < kMinimumSize) || (size > kMaxDevicetreeSize)) {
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
    processor.workPerCycle = node.cell("capacity-dmips-mhz", 0);
    processor.speeds = node.cell("performance-domains", 0);
    processor.turnsOffToWait =
        node.compatible("apple,icestorm") || node.compatible("apple,firestorm");

    if (found < capacity) {
      processors[found] = processor;
    }
    ++found;
    return false;
  });
  return found;
}

// A cluster's registers are a node, which its processors refer to as their performance domain. What
// they can run at is a table each refers to, with a node under it for each speed.
size_t devicetreeSpeeds(const FdtHeader *fdt, SpeedDescription *clusters, size_t capacity) {
  size_t found = 0;
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    // The M1's, whose layout the M1 Pro and Max have too.
    SpeedDescription cluster;
    cluster.identifier = node.phandle();
    if (node.compatible("apple,t8103-cluster-cpufreq") && node.enabled() && cluster.identifier &&
        node.registers(0, cluster.registers.start, cluster.registers.size)) {
      if (found < capacity) {
        clusters[found] = cluster;
      }
      ++found;
    }
    return false;
  });

  for (size_t index = 0; index < std::min(found, capacity); ++index) {
    auto &cluster = clusters[index];
    uint32_t table = 0;
    forEachNode(fdt, [&](const DevicetreeNode &node) {
      if (node.cell("performance-domains", 0) != cluster.identifier) {
        return false;
      }
      table = node.cell("operating-points-v2", 0);
      return true;
    });
    if (!table) {
      continue;
    }

    forEachNode(fdt, [&](const DevicetreeNode &node) {
      if (!node.parent() || (node.parent()->phandle() != table)) {
        return false;
      }
      auto frequency = node.property("opp-hz");
      if (cluster.count < kMaxPerformanceStates) {
        auto &state = cluster.states[cluster.count];
        state.frequency = static_cast<uint32_t>(frequency.number(0, frequency.cells()) / 1000000);
        state.power = node.cell("opp-microwatt", 0) / 1000;
        state.control = node.cell("opp-level", 0);

        // The table has the slowest first, and the ones only some of the processors reach at once
        // last.
        if (node.property("turbo-mode")) {
          ++cluster.sustained;
        }
      }
      ++cluster.count;
      return false;
    });
    std::reverse(cluster.states,
                 cluster.states + std::min<size_t>(cluster.count, kMaxPerformanceStates));
  }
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

bool devicetreeBootSource(const FdtHeader *fdt, SystemBootSource &source) {
  auto partition = chosen(fdt, "desktop,boot-partition");
  auto directory = chosen(fdt, "desktop,boot-directory");
  if (!partition || !directory || (partition.length() != sizeof(source.partition))) {
    return false;
  }

  source = {};
  memcpy(source.partition, partition.bytes(), sizeof(source.partition));
  strncpy(source.directory, directory.text(), sizeof(source.directory) - 1);
  auto tries = chosen(fdt, "desktop,boot-tries");
  source.triesLeft = tries.cells() ? tries.cell(0) : kBootUncounted;
  source.flags = chosen(fdt, "desktop,boot-fell-back") ? kBootFellBack : 0;
  return true;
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

size_t devicetreeMemoryRegions(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                               size_t capacity) {
  size_t found = 0;
  withCompatible(fdt, compatible, [&](const DevicetreeNode &device) {
    auto regions = device.property("memory-region");
    forEachNode(fdt, [&](const DevicetreeNode &node) {
      auto phandle = node.phandle();
      if (!phandle || !node.parent() || !node.parent()->isAt("/reserved-memory", 16) ||
          !node.enabled()) {
        return false;
      }
      for (uint32_t i = 0; i < regions.cells(); ++i) {
        MemoryRange range{};
        if ((regions.cell(i) == phandle) && node.range(0, range.start, range.size)) {
          collect(range, ranges, capacity, found);
          break;
        }
      }
      return false;
    });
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
// a hypervisor has a GICv2m frame because there is no ITS to give it. A Mac's host has msi-ranges
// instead: the interrupts its own ports raise.
bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description) {
  // Requester base, controller phandle, controller specifier and length.
  constexpr uint32_t kEntryCells = 4;

  DevicetreeInterrupts interrupts(fdt);
  return forEachNode(fdt, [&](const DevicetreeNode &host) {
    if (!host.enabled()) {
      return false;
    }

    DevicetreeInterrupt first;
    if (interrupts.range(host, "msi-ranges", first, description.interruptCount)) {
      description.kind = MessageInterruptKind::kPorts;
      description.firstInterrupt = first.line;
      return true;
    }

    auto map = host.property("msi-map");
    if (!map) {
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

namespace {
// Fills `unit` from the node of an IOMMU, or returns false if the kernel has no driver for it or it
// has no registers.
bool describeIommu(const DevicetreeNode &node, DevicetreeInterrupts &interrupts,
                   IommuUnitDescription &unit) {
  if (node.compatible("arm,smmu-v3")) {
    unit.kind = IommuKind::kSmmuV3;
  } else if (node.compatible("apple,t6000-dart")) {
    unit.kind = IommuKind::kDart;
  } else {
    return false;
  }
  if (!node.registers(0, unit.registers.start, unit.registers.size)) {
    return false;
  }

  unit.phandle = node.phandle();
  unit.coherent = static_cast<bool>(node.property("dma-coherent"));

  auto names = node.property("interrupt-names");
  interrupts.forEach(node, [&](uint32_t index, const DevicetreeInterrupt &interrupt) {
    auto name = nameAt(names, index);
    if (!strcmp(name, "eventq") || ((unit.kind == IommuKind::kDart) && !index)) {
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
  return true;
}

// The place in `description` of the unit a reference in the tree names, which is added if it is not
// there yet. Nothing for one that is turned off, and with a line saying so for one the kernel has
// no driver or no room for.
std::optional<size_t> iommuUnit(const FdtHeader *fdt, uint32_t phandle,
                                IommuDescription &description) {
  auto end = description.units + description.unitCount;
  auto unit = std::find_if(description.units, end, [&](const IommuUnitDescription &candidate) {
    return candidate.phandle == phandle;
  });
  if (unit != end) {
    return static_cast<size_t>(unit - description.units);
  }

  DevicetreeInterrupts interrupts(fdt);
  IommuUnitDescription found;
  auto enabled = true;
  auto known = forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (node.phandle() != phandle) {
      return false;
    }
    enabled = node.enabled();
    return enabled && describeIommu(node, interrupts, found);
  });
  if (!enabled) {
    // What is behind it is turned off too.
    return std::nullopt;
  }
  if (!known) {
    DbgPrintf("The kernel has no driver for the IOMMU %x; what is behind it is untranslated",
              phandle);
    return std::nullopt;
  }
  if (description.unitCount == IommuDescription::kMaxUnits) {
    DbgPrintf("There are more than the %zu IOMMUs the kernel keeps; leaving out %x",
              IommuDescription::kMaxUnits, phandle);
    return std::nullopt;
  }
  description.units[description.unitCount] = found;
  return description.unitCount++;
}

// Adds to `device` the streams `node` names in its `iommus`, only those at unit `only` if it is
// given. False if there are none, or one is at a unit the kernel does not have.
//
// An entry is a unit, a stream and, where the unit's #iommu-cells says there is more, the addresses
// the device can use: a start and a size of two cells each.
bool describeStreams(const FdtHeader *fdt, const DevicetreeNode &node,
                     IommuDescription &description, IommuDevice &device,
                     std::optional<size_t> only = std::nullopt) {
  constexpr uint32_t kRangeCells = 5;
  auto list = node.property("iommus");
  auto found = false;
  for (uint32_t at = 0; list && (at + 1 < list.cells());) {
    auto phandle = list.cell(at);
    uint32_t cells = 1;
    forEachNode(fdt, [&](const DevicetreeNode &unit) {
      if (unit.phandle() != phandle) {
        return false;
      }
      cells = unit.cell("#iommu-cells", 1);
      return true;
    });
    if (!cells || (cells >= list.cells()) || (at + cells >= list.cells())) {
      return false;
    }

    auto unit = iommuUnit(fdt, phandle, description);
    if (!only || (unit == only)) {
      if (!unit || (device.streamCount == IommuDevice::kMaxStreams)) {
        return false;
      }
      device.streams[device.streamCount++] = {*unit, list.cell(at + 1)};
      found = true;
      if (cells == kRangeCells) {
        device.addressEnd =
            std::min(device.addressEnd, list.number(at + 2, 2) + list.number(at + 4, 2));
      }
    }
    at += 1 + cells;
  }
  return found;
}

void addDevice(IommuDescription &description, const IommuDevice &device) {
  if (description.deviceCount == IommuDescription::kMaxDevices) {
    DbgPrintf(
        "There are more than the %zu devices behind IOMMUs the kernel keeps; leaving out %llx",
        IommuDescription::kMaxDevices, static_cast<unsigned long long>(device.registers));
    return;
  }
  description.devices[description.deviceCount++] = device;
}

// A USB controller of a Mac's, which has one stream at each of two units. Left out unless the
// kernel has both, since it may use either.
void describeUsb(const FdtHeader *fdt, const DevicetreeNode &node, IommuDescription &description) {
  IommuDevice device;
  uint64_t size = 0;
  if (node.registers(0, device.registers, size) &&
      describeStreams(fdt, node, description, device)) {
    addDevice(description, device);
  }
}

// Adds to `device` the streams of the DMA controller `node` names first in its `dmas`. The device's
// driver has the controller too, since nothing else uses it (services/devicetree/tree.cpp). False
// if there are none.
bool describeDma(const FdtHeader *fdt, const DevicetreeNode &node, IommuDescription &description,
                 IommuDevice &device) {
  auto phandle = node.cell("dmas", 0);
  auto complete = false;
  forEachNode(fdt, [&](const DevicetreeNode &controller) {
    if (!phandle || (controller.phandle() != phandle)) {
      return false;
    }
    complete = controller.enabled() && describeStreams(fdt, controller, description, device);
    return true;
  });
  return complete;
}

// A Mac's sound ports, whose DMA controller has a stream at each of two units.
void describeSoundPorts(const FdtHeader *fdt, const DevicetreeNode &node,
                        IommuDescription &description) {
  IommuDevice device;
  uint64_t size = 0;
  if (node.registers(0, device.registers, size) && describeDma(fdt, node, description, device)) {
    addDevice(description, device);
  }
}

// A Mac's always-on processor, the coprocessor its microphones are behind, and the DMA controller
// that takes what they hear to memory, which its child for sound names.
void describeMicrophones(const FdtHeader *fdt, const DevicetreeNode &node,
                         IommuDescription &description) {
  IommuDevice device;
  uint64_t size = 0;
  if (!node.registers(0, device.registers, size) ||
      !describeStreams(fdt, node, description, device)) {
    return;
  }
  forEachNode(fdt, [&](const DevicetreeNode &child) {
    uint64_t parent = 0;
    if (!child.compatible("apple,aop-audio") || !child.parent()->registers(0, parent, size) ||
        (parent != device.registers)) {
      return false;
    }
    if (describeDma(fdt, child, description, device)) {
      addDevice(description, device);
    }
    return true;
  });
}

// A Mac's display coprocessor, which the boot loader leaves running: the built-in display's with
// the screen lit, and the HDMI port's with nothing to show. What one is given to show is read by
// three streams: its own, and two of the display's unit, which are its DMA's, named by its child,
// and the display's, named by the node of the displays together. It drives the display's registers
// itself, which are its windows after the first, and writes how much of the memory's bandwidth it
// needs to one of the power manager's.
void describeDisplay(const FdtHeader *fdt, const DevicetreeNode &node,
                     IommuDescription &description) {
  IommuDevice device;
  device.running = true;
  uint64_t size = 0;
  if (!node.registers(0, device.registers, size) ||
      !describeStreams(fdt, node, description, device)) {
    return;
  }

  auto complete = false;
  forEachNode(fdt, [&](const DevicetreeNode &child) {
    if (strcmp(child.name(), "piodma") || (child.parent()->phandle() != node.phandle())) {
      return false;
    }
    complete = describeStreams(fdt, child, description, device);
    return true;
  });
  if (!complete) {
    return;
  }

  auto display = device.streams[device.streamCount - 1].unit;
  complete = false;
  forEachNode(fdt, [&](const DevicetreeNode &displays) {
    if (!displays.compatible("apple,display-subsystem")) {
      return false;
    }
    complete = describeStreams(fdt, displays, description, device, display);
    return true;
  });
  if (!complete) {
    return;
  }

  MemoryRange window;
  for (uint32_t i = 1; node.registers(i, window.start, window.size); ++i) {
    collect(window, device.windows, std::size(device.windows), device.windowCount);
  }
  if (auto scratch = node.property("apple,bw-scratch")) {
    forEachNode(fdt, [&](const DevicetreeNode &manager) {
      if (manager.phandle() != scratch.cell(0)) {
        return false;
      }
      if (manager.registers(scratch.cell(1), window.start, window.size)) {
        collect(window, device.windows, std::size(device.windows), device.windowCount);
      }
      return true;
    });
  }
  if (device.windowCount > std::size(device.windows)) {
    DbgPrintf("The display has more than the %zu windows the kernel keeps; leaving it out",
              std::size(device.windows));
    return;
  }
  addDevice(description, device);
}
} // namespace

// Only what is in front of PCIe, and of a Mac's USB controllers, displays and sound. QEMU's virt
// board has no other unit, and the many others of a Mac belong to devices whose drivers, if there
// are any, have no memory of their own to give away.
bool devicetreeIommus(const FdtHeader *fdt, IommuDescription &description) {
  // iommu-map entries: requester base, unit phandle, one cell of stream base (both kinds'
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
      if (description.streamCount == IommuDescription::kMaxStreams) {
        DbgPrintf("iommu-map has more than %zu entries; leaving the rest out",
                  IommuDescription::kMaxStreams);
        break;
      }
      if (auto unit = iommuUnit(fdt, map.cell(at + 1), description)) {
        description.streams[description.streamCount++] = {
            .requesterBase = map.cell(at),
            .streamBase = map.cell(at + 2),
            .count = map.cell(at + 3),
            .unit = *unit,
        };
      }
    }

    // One PCI host's map is all there is room for.
    return true;
  });

  forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (node.compatible("apple,t8103-dwc3") && node.enabled()) {
      describeUsb(fdt, node, description);
    } else if ((node.compatible("apple,t6000-dcp") || node.compatible("apple,t6000-dcpext")) &&
               node.enabled()) {
      describeDisplay(fdt, node, description);
    } else if (node.compatible("apple,t6000-mca") && node.enabled()) {
      describeSoundPorts(fdt, node, description);
    } else if (node.compatible("apple,t6000-aop") && node.enabled()) {
      describeMicrophones(fdt, node, description);
    }
    return false;
  });
  return description.unitCount;
}

// What the kernel tells user space of the machine: the screen the boot loader lit, if there is one,
// which is the same device it is on a PC, and the tree itself, from which the Devicetree service
// publishes the rest (services/devicetree/devicetree.md).
void devicetreeDevices(const FdtHeader *fdt, const MemoryRange &tree, DeviceTableBuilder &builder) {
  DeviceTableEntry description;
  description.name = "devicetree";
  description.identifier("firmware:devicetree");
  description.reg(tree.start, tree.size);
  builder.add(description);

  forEachNode(fdt, [&](const DevicetreeNode &node) {
    MemoryRange pixels;
    FramebufferLayout layout;
    if (!describesFramebuffer(fdt, node, pixels, layout)) {
      return false;
    }
    DeviceTableEntry screen;
    screen.name = node.name();
    screen.identifier("firmware:framebuffer");
    screen.reg(pixels.start, pixels.size);
    screen.framebuffer = layout;
    builder.add(screen);
    return true;
  });
}

// The seeds the firmware gave the kernel's random numbers and its layout, which no program may
// learn. Zeros take their place.
void eraseDevicetreeSeeds(const FdtHeader *fdt) {
  for (auto name : {"rng-seed", "kaslr-seed"}) {
    auto seed = chosen(fdt, name);
    if (seed.length()) {
      memset(const_cast<uint8_t *>(seed.bytes()), 0, seed.length());
    }
  }
}
} // namespace desktop::kernel::boot
