/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the devicetree says of devices
 *   Desktop Devicetree Service
 **********************************************************/
#include "tree.h"

#include <algorithm>
#include <cstring>

namespace desktop::devicetree {
namespace {
// A power domain's register is this many bytes.
constexpr uint32_t kDomainSize = 4;

std::string pathOf(const DevicetreeNode &node) {
  if (!node.parent()) {
    return "";
  }
  return pathOf(*node.parent()) + "/" + node.name();
}

// Calls `visit` with the node at `path`, and returns whether there is one.
template <typename Visit>
bool withPath(const FdtHeader *fdt, const std::string &path, Visit &&visit) {
  return forEachNode(fdt, [&](const DevicetreeNode &node) {
    if (!node.isAt(path.c_str(), path.size())) {
      return false;
    }
    visit(node);
    return true;
  });
}

// The same with the enabled node a phandle names. No node has a phandle of zero.
template <typename Visit> bool withPhandle(const FdtHeader *fdt, uint32_t phandle, Visit &&visit) {
  return phandle && forEachNode(fdt, [&](const DevicetreeNode &node) {
           if ((node.phandle() != phandle) || !node.enabled()) {
             return false;
           }
           visit(node);
           return true;
         });
}

// Calls `visit` with each entry of a property that lists nodes, each a phandle followed by as many
// cells as that node's `counted` property says: the entry's place, its phandle and where its cells
// start. Stops at a phandle that names nothing, since where the next entry starts is then unknown.
template <typename Visit>
void forEachReference(const FdtHeader *fdt, const DevicetreeProperty &list, const char *counted,
                      Visit &&visit) {
  uint32_t index = 0;
  for (uint32_t at = 0; at < list.cells(); ++index) {
    auto phandle = list.cell(at++);
    uint32_t cells = 0;
    if (!withPhandle(fdt, phandle,
                     [&](const DevicetreeNode &node) { cells = node.cell(counted, 0); }) ||
        (cells > list.cells() - at)) {
      return;
    }
    visit(index, phandle, at, cells);
    at += cells;
  }
}

std::vector<std::string> identifiersOf(const DevicetreeNode &node) {
  std::vector<std::string> identifiers;
  auto compatible = node.property("compatible");
  for (auto entry = compatible ? compatible.next(nullptr) : nullptr; entry;
       entry = compatible.next(entry)) {
    if (*entry) {
      identifiers.push_back(std::string("dt:") + entry);
    }
  }
  return identifiers;
}

// Whether the node is a device nothing may drive, whatever drivers are installed. On a Mac these
// are what cannot be repaired: the controller of the flash chip that holds the machine's serial
// number and calibration, the Secure Enclave, and the bus of the power chips.
bool withheld(const FdtHeader *fdt, const DevicetreeNode &node) {
  if (node.compatible("apple,sep") || node.compatible("apple,spmi")) {
    return true;
  }
  auto path = pathOf(node);
  return forEachNode(fdt, [&](const DevicetreeNode &other) {
    return other.parent() && other.compatible("jedec,spi-nor") && (pathOf(*other.parent()) == path);
  });
}

// Whether the kernel or this service has the device already. An IOMMU's registers would let a
// driver turn translation off (kernel/iommu.md), the screen the boot loader lit is in the kernel's
// device table, and the power domains are this service's.
bool taken(const DevicetreeNode &node) {
  return node.property("#iommu-cells") || node.compatible("simple-framebuffer") ||
         node.compatible("apple,pmgr");
}

// The one device whose driver may have the memory its node names, as the kernel has it
// (kernel/machine/arm64/main.cpp): a Mac's GPU. What others name is their firmware's.
constexpr char kOwnsMemory[] = "apple,agx-g13x";

// Stands for the first interrupt that is connected, of a part that names none.
constexpr char kFirstInterrupt[] = "";

// The parts that go to the device they serve rather than being devices themselves: the mailbox of
// one of Apple's coprocessors, the filter that says which memory the SSD's may reach, the PHY of a
// port, which goes to the USB-C port's USB controller or the HDMI port's display, what connects
// that PHY to the display, the registers in which a display says how much of memory's bandwidth it
// needs, and the DMA controller and the clocks of the sound ports, of which the first also goes to
// the coprocessor behind which the microphones are. A device has at most one of each.
struct CompanionKind {
  // The property naming it, in its first cell.
  const char *property;

  // Null for one that is never taken for a device, since its node is not compatible with anything.
  const char *compatible;

  // The name of the one of its interrupts the device needs, or null for none.
  const char *interrupt;
};
constexpr CompanionKind kCompanions[] = {
    {"mboxes", "apple,asc-mailbox-v4", "recv-not-empty"},
    {"apple,sart", "apple,t6000-sart", nullptr},
    {"phys", "apple,t8103-atcphy", nullptr},
    {"mux-controls", "apple,t6000-display-crossbar", nullptr},
    {"apple,bw-scratch", nullptr, nullptr},
    {"dmas", "apple,admac", kFirstInterrupt},
    {"clocks", "apple,nco", nullptr},
};

bool isCompanion(const DevicetreeNode &node) {
  return std::any_of(std::begin(kCompanions), std::end(kCompanions),
                     [&](const CompanionKind &kind) {
                       return kind.compatible && node.compatible(kind.compatible);
                     });
}

// Calls `visit` with each companion of a device and its kind. A part of the device that has a node
// but no registers, as a coprocessor's sound has, may name one for it.
template <typename Visit>
void forEachCompanion(const FdtHeader *fdt, const DevicetreeNode &node, Visit &&visit) {
  constexpr size_t kKinds = std::size(kCompanions);
  uint32_t phandles[kKinds];
  auto name = [&](const DevicetreeNode &from) {
    for (size_t i = 0; i < kKinds; ++i) {
      phandles[i] = phandles[i] ? phandles[i] : from.cell(kCompanions[i].property, 0);
    }
  };
  std::fill(std::begin(phandles), std::end(phandles), 0);
  name(node);
  auto path = pathOf(node);
  forEachNode(fdt, [&](const DevicetreeNode &part) {
    if (part.parent() && part.parent()->isAt(path.c_str(), path.size()) && !part.property("reg") &&
        part.enabled()) {
      name(part);
    }
    return false;
  });

  for (size_t i = 0; i < kKinds; ++i) {
    const auto &kind = kCompanions[i];
    withPhandle(fdt, phandles[i], [&](const DevicetreeNode &companion) {
      if (!kind.compatible || companion.compatible(kind.compatible)) {
        visit(kind, companion);
      }
    });
  }
}

// The place of `name` in a property that lists text, if it is there.
std::optional<uint32_t> placeOf(const DevicetreeProperty &list, const char *name) {
  uint32_t place = 0;
  for (auto entry = list ? list.next(nullptr) : nullptr; entry; entry = list.next(entry)) {
    if (!std::strcmp(entry, name)) {
      return place;
    }
    ++place;
  }
  return std::nullopt;
}

// The register of a power domain, if the node is one this service drives.
std::optional<PowerDomain> domainAt(const DevicetreeNode &domain) {
  uint64_t block = 0;
  uint64_t blockSize = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
  if (!domain.compatible("apple,pmgr-pwrstate") || !domain.parent() ||
      !domain.parent()->compatible("apple,pmgr") ||
      !domain.parent()->registers(0, block, blockSize) || !domain.range(0, offset, size) ||
      (size != kDomainSize) || (offset % kDomainSize) || (offset >= blockSize)) {
    return std::nullopt;
  }
  return PowerDomain{block + offset, domain.property("label").text(),
                     static_cast<bool>(domain.property("apple,externally-clocked"))};
}

// Calls `visit` with each device a processor reaches the registers of.
template <typename Visit> void forEachDevice(const FdtHeader *fdt, Visit &&visit) {
  forEachNode(fdt, [&](const DevicetreeNode &node) {
    uint64_t address = 0;
    uint64_t size = 0;
    if (node.parent() && node.property("compatible") && node.enabled() &&
        node.registers(0, address, size) && size) {
      visit(node);
    }
    return false;
  });
}
} // namespace

Description Tree::describe(const DevicetreeNode &node) const {
  Description device;
  device.path = pathOf(node);
  device.identifiers = identifiersOf(node);
  uint64_t address = 0;
  uint64_t size = 0;
  for (uint32_t i = 0; node.registers(i, address, size); ++i) {
    device.registers.push_back({address, size, address});
  }

  // A PCI host bridge's ranges are both its resource apertures and its address translation.
  if (node.compatible("pci-host-ecam-generic") || node.compatible("apple,pcie")) {
    forEachPciWindow(node, [&](uint64_t start, uint64_t length, uint64_t bus) {
      device.registers.push_back({start, length, bus});
    });
  }

  DevicetreeInterrupts interrupts(fdt_);
  interrupts.forEach(node, [&](uint32_t, const DevicetreeInterrupt &interrupt) {
    if (device.interrupt) {
      device.moreInterrupts.push_back(interrupt);
    } else {
      device.interrupt = interrupt;
    }
  });

  forEachCompanion(fdt_, node, [&](const CompanionKind &kind, const DevicetreeNode &companion) {
    Companion each{kind.property, pathOf(companion), static_cast<uint32_t>(device.registers.size()),
                   0, std::nullopt};
    while (companion.registers(each.registerCount, address, size)) {
      device.registers.push_back({address, size, address});
      ++each.registerCount;
    }
    if (!each.registerCount) {
      return;
    }

    auto first = kind.interrupt == kFirstInterrupt;
    auto wanted = (kind.interrupt && !first)
                      ? placeOf(companion.property("interrupt-names"), kind.interrupt)
                      : std::nullopt;
    if (wanted || first) {
      interrupts.forEach(companion, [&](uint32_t place, const DevicetreeInterrupt &interrupt) {
        if (first ? !each.interrupt : (place == *wanted)) {
          device.moreInterrupts.push_back(interrupt);
          each.interrupt = static_cast<uint32_t>(device.moreInterrupts.size());
        }
      });
    }
    device.companions.push_back(std::move(each));
  });

  // Of a reservation with several ranges, the first.
  if (node.compatible(kOwnsMemory)) {
    auto names = node.property("memory-region-names");
    auto name = names ? names.next(nullptr) : nullptr;
    auto regions = node.property("memory-region");
    for (uint32_t i = 0; name && (i < regions.cells()); ++i, name = names.next(name)) {
      withPhandle(fdt_, regions.cell(i), [&](const DevicetreeNode &region) {
        if (region.range(0, address, size) && size) {
          device.memory.push_back({name, static_cast<uint32_t>(device.registers.size())});
          device.registers.push_back({address, size, address});
        }
      });
    }
  }
  return device;
}

std::vector<Description> Tree::devices() const {
  std::vector<Description> found;
  forEachDevice(fdt_, [&](const DevicetreeNode &node) {
    if (!taken(node) && !isCompanion(node) && !withheld(fdt_, node)) {
      found.push_back(describe(node));
    }
  });
  return found;
}

std::optional<Companion> Tree::companion(const std::string &path, const char *property) const {
  std::optional<Companion> found;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    for (auto &companion : describe(node).companions) {
      if (companion.property == property) {
        found = std::move(companion);
      }
    }
  });
  return found;
}

std::optional<uint32_t> Tree::memory(const std::string &path, const char *name) const {
  std::optional<uint32_t> found;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    for (const auto &memory : describe(node).memory) {
      if (memory.name == name) {
        found = memory.registers;
      }
    }
  });
  return found;
}

std::vector<std::string> Tree::withheldDevices() const {
  std::vector<std::string> found;
  forEachDevice(fdt_, [&](const DevicetreeNode &node) {
    if (withheld(fdt_, node)) {
      found.push_back(pathOf(node));
    }
  });
  return found;
}

std::optional<std::vector<uint8_t>> Tree::property(const std::string &path,
                                                   const char *name) const {
  std::optional<std::vector<uint8_t>> value;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    if (auto found = node.property(name)) {
      value.emplace(found.bytes(), found.bytes() + found.length());
    }
  });
  return value;
}

std::optional<std::vector<PowerDomain>> Tree::powerDomains(const std::string &path) const {
  std::vector<PowerDomain> domains;
  std::vector<uint32_t> pending;
  std::vector<uint32_t> done;
  auto usable = true;

  // Depth first, so that a domain comes after every one it depends on. A domain that is still
  // pending when it is reached again depends on itself, which no order satisfies, and a list that
  // names something the tree does not have is not one to act on part of.
  auto visit = [&](auto &&self, const DevicetreeNode &node) -> void {
    auto list = node.property("power-domains");
    uint32_t read = 0;
    forEachReference(fdt_, list, "#power-domain-cells",
                     [&](uint32_t, uint32_t phandle, uint32_t at, uint32_t cells) {
                       read = at + cells;
                       if (!usable ||
                           (std::find(done.begin(), done.end(), phandle) != done.end())) {
                         return;
                       }
                       if (std::find(pending.begin(), pending.end(), phandle) != pending.end()) {
                         usable = false;
                         return;
                       }

                       pending.push_back(phandle);
                       withPhandle(fdt_, phandle, [&](const DevicetreeNode &domain) {
                         self(self, domain);
                         if (auto found = domainAt(domain)) {
                           domains.push_back(std::move(*found));
                         } else {
                           usable = false;
                         }
                       });
                       pending.pop_back();
                       done.push_back(phandle);
                     });
    if (read != list.cells()) {
      usable = false;
    }
  };

  // What reaches memory has to have its IOMMU on too, whose registers the kernel writes once there
  // is memory to reach.
  auto visitAll = [&](const DevicetreeNode &node) {
    visit(visit, node);
    forEachReference(fdt_, node.property("iommus"), "#iommu-cells",
                     [&](uint32_t, uint32_t phandle, uint32_t, uint32_t) {
                       withPhandle(fdt_, phandle,
                                   [&](const DevicetreeNode &unit) { visit(visit, unit); });
                     });
  };
  auto found = withPath(fdt_, path, [&](const DevicetreeNode &node) {
    visitAll(node);
    forEachCompanion(fdt_, node, [&](const CompanionKind &, const DevicetreeNode &companion) {
      visitAll(companion);
    });
  });
  if (!found || !usable) {
    return std::nullopt;
  }
  return domains;
}

std::optional<std::vector<PowerDomain>> Tree::resets(const std::string &path) const {
  std::vector<PowerDomain> domains;
  auto usable = false;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    auto list = node.property("resets");
    uint32_t read = 0;
    usable = list.cells() != 0;
    forEachReference(fdt_, list, "#reset-cells",
                     [&](uint32_t, uint32_t phandle, uint32_t at, uint32_t cells) {
                       read = at + cells;
                       withPhandle(fdt_, phandle, [&](const DevicetreeNode &domain) {
                         if (auto found = domainAt(domain)) {
                           domains.push_back(std::move(*found));
                         } else {
                           usable = false;
                         }
                       });
                     });
    usable = usable && (read == list.cells());
  });
  return usable ? std::optional(std::move(domains)) : std::nullopt;
}

std::optional<Pin> Tree::pin(const std::string &path, const char *property, uint32_t index) const {
  std::optional<Pin> found;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    auto list = node.property(property);
    forEachReference(fdt_, list, "#gpio-cells",
                     [&](uint32_t place, uint32_t phandle, uint32_t at, uint32_t cells) {
                       if ((place != index) || (cells != 2)) {
                         return;
                       }
                       withPhandle(fdt_, phandle, [&](const DevicetreeNode &controller) {
                         // One that is part of another device has no registers of its own.
                         uint64_t address = 0;
                         uint64_t size = 0;
                         auto device = &controller;
                         while (device->parent() && !device->registers(0, address, size)) {
                           device = device->parent();
                         }
                         found = Pin{pathOf(*device), static_cast<uint16_t>(list.cell(at)),
                                     list.cell(at + 1)};
                       });
                     });
  });
  return found;
}

// Apple's pin controllers give a pin and its function in one cell, the function above.
std::vector<Pin> Tree::pinFunctions(const std::string &path) const {
  std::vector<Pin> functions;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    auto states = node.property("pinctrl-0");
    for (uint32_t i = 0; i < states.cells(); ++i) {
      withPhandle(fdt_, states.cell(i), [&](const DevicetreeNode &state) {
        if (!state.parent() || !state.parent()->compatible("apple,pinctrl")) {
          return;
        }
        auto controller = pathOf(*state.parent());
        auto pins = state.property("pinmux");
        for (uint32_t at = 0; at < pins.cells(); ++at) {
          functions.push_back(
              {controller, static_cast<uint16_t>(pins.cell(at)), pins.cell(at) >> 16});
        }
      });
    }
  });
  return functions;
}

std::optional<Pin> Tree::pinInterrupt(const std::string &path) const {
  std::optional<Pin> found;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    auto list = node.property("interrupts-extended");
    uint32_t phandle = list.cells() ? list.cell(0) : 0;
    uint32_t at = 1;
    if (!list) {
      list = node.property("interrupts");
      at = 0;
      for (auto each = &node; each && !phandle; each = each->parent()) {
        phandle = each->cell("interrupt-parent", 0);
      }
    }
    withPhandle(fdt_, phandle, [&](const DevicetreeNode &controller) {
      if (controller.property("gpio-controller") && (controller.cell("#interrupt-cells", 0) == 2) &&
          (at + 2 <= list.cells())) {
        found = Pin{pathOf(controller), static_cast<uint16_t>(list.cell(at)), list.cell(at + 1)};
      }
    });
  });
  return found;
}

std::optional<std::string> Tree::connected(const std::string &path, uint32_t port) const {
  std::optional<std::string> found;
  forEachNode(fdt_, [&](const DevicetreeNode &node) {
    auto place = node.parent();
    auto ports = place ? place->parent() : nullptr;
    auto far = node.cell("remote-endpoint", 0);
    if (!far || !ports || !ports->parent() || (place->cell("reg", ~0u) != port) ||
        !ports->parent()->isAt(path.c_str(), path.size())) {
      return false;
    }
    withPhandle(fdt_, far, [&](const DevicetreeNode &end) {
      auto device = end.parent();
      while (device && !(device->property("compatible") && device->property("reg"))) {
        device = device->parent();
      }
      if (device) {
        found = pathOf(*device);
      }
    });
    return true;
  });
  return found;
}

std::vector<std::string> Tree::machine() const {
  std::vector<std::string> identifiers;
  forEachNode(fdt_, [&](const DevicetreeNode &node) {
    if (node.parent()) {
      return false;
    }
    identifiers = identifiersOf(node);
    return true;
  });
  return identifiers;
}

std::optional<uint32_t> Tree::clock(const std::string &path, uint32_t index) const {
  std::optional<uint32_t> hertz;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    forEachReference(fdt_, node.property("clocks"), "#clock-cells",
                     [&](uint32_t place, uint32_t phandle, uint32_t, uint32_t) {
                       if (place != index) {
                         return;
                       }
                       withPhandle(fdt_, phandle, [&](const DevicetreeNode &clock) {
                         if (clock.compatible("fixed-clock") && clock.property("clock-frequency")) {
                           hertz = clock.cell("clock-frequency", 0);
                         }
                       });
                     });
  });
  return hertz;
}

std::optional<ChipValue> Tree::chipValue(const std::string &path, const char *name) const {
  // The chip's address on its bus is followed by a cell that is zero for a chip of its own, and a
  // value is in a layout under the chip, a few bytes at an address, or some of one byte's bits.
  constexpr uint64_t kMostBytes = sizeof(uint64_t);
  auto valueAt = [&](const DevicetreeNode &cell) -> std::optional<ChipValue> {
    auto layout = cell.parent();
    auto chip = layout ? layout->parent() : nullptr;
    auto bus = chip ? chip->parent() : nullptr;
    uint64_t registers = 0;
    uint64_t size = 0;
    uint64_t address = 0;
    uint64_t length = 0;
    if (!bus || !layout->compatible("fixed-layout") || !chip->compatible("apple,maverick-pmic") ||
        !bus->compatible("apple,spmi") || !bus->registers(0, registers, size) ||
        !cell.range(0, address, length) || !length || (length > kMostBytes) ||
        (address > UINT16_MAX + 1 - length)) {
      return std::nullopt;
    }
    auto place = chip->property("reg");
    auto bits = cell.property("bits");
    if ((place.cells() != 2) || (place.cell(0) > 0xf) || place.cell(1) ||
        (bits && ((length != 1) || (bits.cells() != 2) || (bits.cell(0) > 7) || !bits.cell(1) ||
                  (bits.cell(1) > 8 - bits.cell(0))))) {
      return std::nullopt;
    }
    return ChipValue{registers, static_cast<uint8_t>(place.cell(0)), static_cast<uint16_t>(address),
                     static_cast<uint8_t>(bits ? bits.cell(0) : 0),
                     static_cast<uint8_t>(bits ? bits.cell(1) : 8 * length)};
  };

  std::optional<ChipValue> found;
  withPath(fdt_, path, [&](const DevicetreeNode &node) {
    auto wanted = placeOf(node.property("nvmem-cell-names"), name);
    if (!wanted) {
      return;
    }
    forEachReference(fdt_, node.property("nvmem-cells"), "#nvmem-cell-cells",
                     [&](uint32_t place, uint32_t phandle, uint32_t, uint32_t cells) {
                       if ((place == *wanted) && !cells) {
                         withPhandle(fdt_, phandle,
                                     [&](const DevicetreeNode &cell) { found = valueAt(cell); });
                       }
                     });
  });
  return found;
}

std::vector<Child> Tree::children(const std::string &path) const {
  std::vector<Child> found;
  forEachNode(fdt_, [&](const DevicetreeNode &node) {
    if (node.parent() && node.parent()->isAt(path.c_str(), path.size()) && node.enabled()) {
      found.push_back({pathOf(node), identifiersOf(node), node.cell("reg", 0)});
    }
    return false;
  });
  return found;
}
} // namespace desktop::devicetree
