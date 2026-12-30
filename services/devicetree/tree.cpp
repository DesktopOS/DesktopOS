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

std::vector<Description> Tree::devices() const {
  std::vector<Description> found;
  DevicetreeInterrupts interrupts(fdt_);
  forEachDevice(fdt_, [&](const DevicetreeNode &node) {
    if (taken(node) || withheld(fdt_, node)) {
      return;
    }

    Description device;
    device.path = pathOf(node);
    device.identifiers = identifiersOf(node);
    uint64_t address = 0;
    uint64_t size = 0;
    for (uint32_t i = 0; node.registers(i, address, size); ++i) {
      device.registers.push_back({address, size, address});
    }

    // A PCI host bridge's ranges are both its resource apertures and its address translation.
    if (node.compatible("pci-host-ecam-generic")) {
      forEachPciWindow(node, [&](uint64_t start, uint64_t length, uint64_t bus) {
        device.registers.push_back({start, length, bus});
      });
    }

    interrupts.forEach(node, [&](uint32_t, const DevicetreeInterrupt &interrupt) {
      if (!device.interrupt) {
        device.interrupt = interrupt;
      }
    });
    found.push_back(std::move(device));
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

                         uint64_t block = 0;
                         uint64_t blockSize = 0;
                         uint64_t offset = 0;
                         uint64_t size = 0;
                         if (!domain.compatible("apple,pmgr-pwrstate") || !domain.parent() ||
                             !domain.parent()->compatible("apple,pmgr") ||
                             !domain.parent()->registers(0, block, blockSize) ||
                             !domain.range(0, offset, size) || (size != kDomainSize) ||
                             (offset % kDomainSize) || (offset >= blockSize)) {
                           usable = false;
                           return;
                         }
                         domains.push_back({block + offset, domain.property("label").text()});
                       });
                       pending.pop_back();
                       done.push_back(phandle);
                     });
    if (read != list.cells()) {
      usable = false;
    }
  };

  if (!withPath(fdt_, path, [&](const DevicetreeNode &node) { visit(visit, node); }) || !usable) {
    return std::nullopt;
  }
  return domains;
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
                         found = Pin{pathOf(controller), static_cast<uint16_t>(list.cell(at)),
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

std::vector<Child> Tree::children(const std::string &path) const {
  std::vector<Child> found;
  forEachNode(fdt_, [&](const DevicetreeNode &node) {
    if (node.parent() && node.parent()->isAt(path.c_str(), path.size()) && node.enabled()) {
      auto identifiers = identifiersOf(node);
      if (!identifiers.empty()) {
        found.push_back({pathOf(node), std::move(identifiers), node.cell("reg", 0)});
      }
    }
    return false;
  });
  return found;
}
} // namespace desktop::devicetree
