/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI functions in the namespace
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/log.h>
#include <string>
#include <vector>

// Where the namespace describes a PCI function, and where its interrupt pin is routed. A function
// is found by walking from its host bridge down the bridges firmware numbered, reading their bus
// numbers from configuration space, and matching each bridge's _ADR among the namespace node's
// children; the namespace may stop describing the way before the function, since firmware describes
// only the devices it has methods for. See services/acpi/acpi.md#pci-functions.
namespace desktop::acpi {
namespace {
constexpr unsigned kDevicesPerBus = 32;
constexpr unsigned kFunctionsPerDevice = 8;
constexpr UINT32 kVendorId = 0x00;
constexpr UINT32 kHeaderType = 0x0e;
constexpr UINT32 kSecondaryBus = 0x19;
constexpr UINT32 kSubordinateBus = 0x1a;
constexpr uint64_t kNoVendor = 0xffff;
constexpr uint64_t kMultiFunction = 0x80;
constexpr uint64_t kHeaderTypeMask = 0x7f;
constexpr uint64_t kHeaderBridge = 1;
constexpr unsigned kEveryFunction = 0xffff;

// The pins a PCI function's Interrupt Pin register names: 1 for INTA to 4 for INTD.
constexpr unsigned kPins = 4;

uint64_t readConfiguration(uint16_t segment, unsigned bus, unsigned device, unsigned function,
                           UINT32 offset, UINT32 width) {
  ACPI_PCI_ID id = {.Segment = segment,
                    .Bus = static_cast<UINT16>(bus),
                    .Device = static_cast<UINT16>(device),
                    .Function = static_cast<UINT16>(function)};
  UINT64 value = 0;
  return ACPI_SUCCESS(AcpiOsReadPciConfiguration(&id, offset, &value, width)) ? value : ~UINT64{0};
}

ACPI_STATUS takeHandle(ACPI_HANDLE device, UINT32, void *context, void **) {
  auto &found = *static_cast<std::vector<ACPI_HANDLE> *>(context);
  if (std::find(found.begin(), found.end(), device) == found.end()) {
    found.push_back(device);
  }
  return AE_OK;
}

std::string pathOf(ACPI_HANDLE node) {
  char path[256] = {};
  ACPI_BUFFER buffer = {sizeof(path), path};
  return ACPI_SUCCESS(AcpiGetName(node, ACPI_FULL_PATHNAME, &buffer)) ? path : std::string();
}

// The child of `parent` whose _ADR names `device` and `function`, or every function of `device`.
// Null if none does, or `parent` is null because the namespace stopped describing the way above.
ACPI_HANDLE childAt(ACPI_HANDLE parent, unsigned device, unsigned function) {
  if (!parent) {
    return nullptr;
  }

  ACPI_HANDLE child = nullptr;
  while (ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_DEVICE, parent, child, &child))) {
    ACPI_OBJECT value = {};
    ACPI_BUFFER buffer = {sizeof(value), &value};
    char method[] = METHOD_NAME__ADR;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(child, method, nullptr, &buffer, ACPI_TYPE_INTEGER))) {
      continue;
    }

    auto named = static_cast<unsigned>((value.Integer.Value >> 16) & 0xffff);
    auto functions = static_cast<unsigned>(value.Integer.Value & 0xffff);
    if ((named == device) && ((functions == function) || (functions == kEveryFunction))) {
      return child;
    }
  }
  return nullptr;
}

// One bus on the way down from a host bridge: its number, the namespace node of the bridge whose
// secondary bus it is (the host bridge itself for the first, and null where the namespace does not
// describe that bridge), and that bridge's device number on the bus above, which swizzling uses.
struct Level {
  unsigned bus;
  ACPI_HANDLE node;
  unsigned bridgeDevice;
};

// The buses from the host bridge `root`, whose first bus is `first`, down to `bus`, through the
// bridges whose secondary and subordinate bus numbers firmware programmed to cover it. Empty if
// `bus` is not below this bridge.
std::vector<Level> levelsTo(ACPI_HANDLE root, uint16_t segment, unsigned first, unsigned bus) {
  std::vector<Level> levels = {{.bus = first, .node = root, .bridgeDevice = 0}};
  while (levels.back().bus != bus) {
    // A bus number only increases on the way down, so this ends; the bound guards firmware that
    // numbered a loop.
    if (levels.size() > 256) {
      return {};
    }

    auto current = levels.back();
    auto found = false;
    for (unsigned device = 0; (device < kDevicesPerBus) && !found; ++device) {
      for (unsigned function = 0; function < kFunctionsPerDevice; ++function) {
        if (readConfiguration(segment, current.bus, device, function, kVendorId, 16) == kNoVendor) {
          if (!function) {
            break;
          }
          continue;
        }

        auto header = readConfiguration(segment, current.bus, device, function, kHeaderType, 8);
        if ((header & kHeaderTypeMask) == kHeaderBridge) {
          auto secondary = static_cast<unsigned>(
              readConfiguration(segment, current.bus, device, function, kSecondaryBus, 8));
          auto subordinate = static_cast<unsigned>(
              readConfiguration(segment, current.bus, device, function, kSubordinateBus, 8));
          if ((secondary > current.bus) && (secondary <= bus) && (bus <= subordinate)) {
            levels.push_back({.bus = secondary,
                              .node = childAt(current.node, device, function),
                              .bridgeDevice = device});
            found = true;
            break;
          }
        }

        if (!function && !(header & kMultiFunction)) {
          break;
        }
      }
    }

    if (!found) {
      return {};
    }
  }
  return levels;
}

// The way to a function: the buses down to its own, and its own node, if the namespace has one.
struct Located {
  std::vector<Level> levels;
  ACPI_HANDLE node = nullptr;
};

Located locate(const PciFunction &function) {
  std::vector<ACPI_HANDLE> roots;
  char hostBridge[] = "PNP0A08";
  char pciBridge[] = "PNP0A03";
  AcpiGetDevices(hostBridge, takeHandle, &roots, nullptr);
  AcpiGetDevices(pciBridge, takeHandle, &roots, nullptr);

  auto bus = static_cast<unsigned>(function.requester >> 8);
  auto device = static_cast<unsigned>((function.requester >> 3) & 0x1f);
  auto number = static_cast<unsigned>(function.requester & 7);
  for (auto *root : roots) {
    auto first = evaluateInteger(root, METHOD_NAME__BBN);
    if ((evaluateInteger(root, METHOD_NAME__SEG) != function.segment) || (first > bus)) {
      continue;
    }

    auto levels = levelsTo(root, function.segment, static_cast<unsigned>(first), bus);
    if (levels.empty()) {
      continue;
    }

    auto node = childAt(levels.back().node, device, number);
    return {.levels = std::move(levels), .node = node};
  }
  return {};
}

struct LinkSearch {
  uint32_t wanted;
  uint32_t seen = 0;
  uint32_t interrupt = 0;
  uint32_t flags = 0;
  bool found = false;
};

// The `wanted`th interrupt descriptor of a link device's current settings, and its first line.
ACPI_STATUS readLink(ACPI_RESOURCE *resource, void *context) {
  auto &search = *static_cast<LinkSearch *>(context);
  if (search.found) {
    return AE_OK;
  }

  uint32_t number = 0;
  UINT8 triggering = 0;
  UINT8 polarity = 0;
  auto isa = false;
  if ((resource->Type == ACPI_RESOURCE_TYPE_IRQ) && resource->Data.Irq.InterruptCount) {
    number = resource->Data.Irq.Interrupts[0];
    triggering = resource->Data.Irq.Triggering;
    polarity = resource->Data.Irq.Polarity;
    isa = true;
  } else if ((resource->Type == ACPI_RESOURCE_TYPE_EXTENDED_IRQ) &&
             resource->Data.ExtendedIrq.InterruptCount) {
    number = resource->Data.ExtendedIrq.Interrupts[0];
    triggering = resource->Data.ExtendedIrq.Triggering;
    polarity = resource->Data.ExtendedIrq.Polarity;
  } else {
    return AE_OK;
  }

  if (search.seen++ != search.wanted) {
    return AE_OK;
  }

  // ACPI_LEVEL_SENSITIVE is zero; see devices.cpp.
  uint32_t flags = 0;
  if (triggering == ACPI_LEVEL_SENSITIVE) {
    flags |= kInterruptLevel;
  }
  if (polarity == ACPI_ACTIVE_LOW) {
    flags |= kInterruptActiveLow;
  }
  if (isa) {
    interruptOverride(number, number, flags);
  }

  search.interrupt = number;
  search.flags = flags;
  search.found = number != 0;
  return AE_OK;
}

enum class Route { kNone, kRouted, kUnassigned };

// The entry of `node`'s _PRT for `device`'s `pin` (0 for INTA), resolved: a global system
// interrupt where the entry names one, or the current setting of the PCI interrupt link device it
// names instead. kNone if the node has no _PRT or the table has no such entry, and kUnassigned for
// a link with no interrupt set, whose _PRS this service does not choose from.
Route lookupRoute(ACPI_HANDLE node, unsigned device, unsigned pin, PciDescription &into) {
  ACPI_BUFFER buffer = {ACPI_ALLOCATE_BUFFER, nullptr};
  if (ACPI_FAILURE(AcpiGetIrqRoutingTable(node, &buffer)) || !buffer.Pointer) {
    return Route::kNone;
  }

  auto route = Route::kNone;
  auto *bytes = static_cast<uint8_t *>(buffer.Pointer);
  for (size_t at = 0; at + sizeof(ACPI_PCI_ROUTING_TABLE) <= buffer.Length;) {
    auto *entry = reinterpret_cast<ACPI_PCI_ROUTING_TABLE *>(bytes + at);
    if (!entry->Length) {
      break;
    }
    at += entry->Length;

    if ((((entry->Address >> 16) & 0xffff) != device) || (entry->Pin != pin)) {
      continue;
    }

    if (!entry->Source[0]) {
      // PCI's own sense: shared, level-triggered and active low.
      into.interrupt = entry->SourceIndex;
      into.flags = kInterruptLevel | kInterruptActiveLow;
      route = Route::kRouted;
      break;
    }

    ACPI_HANDLE link = nullptr;
    LinkSearch search = {.wanted = entry->SourceIndex};
    char crs[] = METHOD_NAME__CRS;
    if (ACPI_SUCCESS(AcpiGetHandle(node, entry->Source, &link))) {
      AcpiWalkResources(link, crs, readLink, &search);
    }
    into.link = link ? pathOf(link) : std::string(entry->Source);
    if (search.found) {
      into.interrupt = search.interrupt;
      into.flags = search.flags;
      route = Route::kRouted;
    } else {
      route = Route::kUnassigned;
    }
    break;
  }

  ACPI_FREE(buffer.Pointer);
  return route;
}
} // namespace

std::vector<void *> pciNodes(const PciFunction &function) {
  auto located = locate(function);
  std::vector<void *> nodes;
  for (const auto &level : located.levels) {
    if (!level.node) {
      break;
    }
    nodes.push_back(level.node);
  }
  if (located.node && (nodes.size() == located.levels.size())) {
    nodes.push_back(located.node);
  }
  return nodes;
}

PciDescription describePciFunction(const PciFunction &function, uint8_t pin) {
  PciDescription description;
  auto located = locate(function);
  if (located.node) {
    description.path = pathOf(located.node);
  }

  if (!pin || (pin > kPins) || located.levels.empty()) {
    return description;
  }

  // Up from the function's bus: the nearest bridge whose _PRT routes the pin decides it. Through
  // one that does not, the pin is swizzled as a PCI-to-PCI bridge routes it, the device's number
  // rotating the four pins, and looked up again as the bridge's own pin on the bus above.
  auto device = static_cast<unsigned>((function.requester >> 3) & 0x1f);
  unsigned index = pin - 1u;
  for (auto level = located.levels.rbegin(); level != located.levels.rend(); ++level) {
    if (level->node) {
      auto route = lookupRoute(static_cast<ACPI_HANDLE>(level->node), device, index, description);
      if (route != Route::kNone) {
        description.routed = route == Route::kRouted;
        return description;
      }
    }

    index = (index + device) % kPins;
    device = level->bridgeDevice;
  }
  return description;
}
} // namespace desktop::acpi
