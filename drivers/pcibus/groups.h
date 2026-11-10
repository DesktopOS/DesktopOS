/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI isolation groups
 *   Desktop PCI Bus Driver
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>

// Which PCI functions can reach one another without passing an IOMMU.
//
// A write from a function goes up toward the root complex, where the IOMMU is, unless something on
// the way routes it elsewhere first: a switch or root port forwarding it to a peer whose window it
// falls in, or a multi-function device delivering it to another of its own functions. Access
// Control Services (ACS) is how a port or function says it does not: with source validation,
// request and completion redirect and upstream forwarding in force, peer-to-peer requests go up to
// the root complex instead. Functions between which nothing guarantees that form an isolation
// group, as Linux forms its IOMMU groups (pci_device_group): an IOMMU confines each function's
// memory, but a driver can make its function write a peer's registers in the same group.
//
// Kept apart from PciBus, which reads configuration space, so the rule can be checked on the host
// against a machine's description; see groups_test.cpp.
namespace desktop::pcibus {

// The PCI Express capability's device/port type (PCI Express Base 6.0, 7.5.3.2).
enum class PortType : uint8_t {
  kEndpoint = 0x0,
  kLegacyEndpoint = 0x1,
  kRootPort = 0x4,
  kUpstreamPort = 0x5,
  kDownstreamPort = 0x6,
  kExpressToPciBridge = 0x7,
  kPciToExpressBridge = 0x8,
  kIntegratedEndpoint = 0x9,
  kEventCollector = 0xa,
};

// ACS capability and control bits (7.7.8.2, 7.7.8.3).
constexpr uint16_t kAcsSourceValidation = 1u << 0;
constexpr uint16_t kAcsTranslationBlocking = 1u << 1;
constexpr uint16_t kAcsRequestRedirect = 1u << 2;
constexpr uint16_t kAcsCompletionRedirect = 1u << 3;
constexpr uint16_t kAcsUpstreamForwarding = 1u << 4;
constexpr uint16_t kAcsEgressControl = 1u << 5;

// What isolation needs in force, as Linux's REQ_ACS_FLAGS.
constexpr uint16_t kAcsIsolating =
    kAcsSourceValidation | kAcsRequestRedirect | kAcsCompletionRedirect | kAcsUpstreamForwarding;

// What PciBus turns on wherever a function offers it: isolation, and translation blocking, since no
// device is allowed address translation services and so none may present an address as already
// translated.
constexpr uint16_t kAcsEnabled = kAcsIsolating | kAcsTranslationBlocking;

// One function, a bridge or not, as grouping needs it.
struct GroupFunction {
  uint8_t bus = 0;
  uint8_t device = 0;
  uint8_t function = 0;

  // Whether it has a PCI Express capability, and its port type if so. A function without one is
  // conventional PCI, where every function on a bus sees every other's requests.
  bool express = false;
  PortType type = PortType::kEndpoint;

  // The header type's multi-function bit.
  bool multifunction = false;

  // Its ACS capability, if it has one: what the capability offers, and what is in force.
  bool acs = false;
  uint16_t acsCapabilities = 0;
  uint16_t acsControl = 0;

  // The index of the bridge whose secondary bus it is on, or -1 for the root bus.
  int parent = -1;
};

namespace detail {
inline size_t find(std::vector<size_t> &sets, size_t at) {
  while (sets[at] != at) {
    sets[at] = sets[sets[at]];
    at = sets[at];
  }
  return at;
}

inline void join(std::vector<size_t> &sets, size_t a, size_t b) {
  a = find(sets, a);
  b = find(sets, b);
  if (a != b) {
    sets[std::max(a, b)] = std::min(a, b);
  }
}

// Whether ACS has the controls isolation needs in force, counting one the capability does not
// offer as in force, as the specification has a function without it behave (Linux's
// pci_acs_flags_enabled).
inline bool acsInForce(const GroupFunction &function) {
  if (!function.acs) {
    return false;
  }
  auto needed = kAcsIsolating & (function.acsCapabilities | kAcsEgressControl);
  return (function.acsControl & needed) == needed;
}
} // namespace detail

// Whether nothing at `function` lets one function's requests reach a peer without going upstream
// (Linux's pci_acs_enabled). Conventional functions and bridges to conventional buses never
// isolate. Root and downstream ports isolate the buses below them with ACS in force; any other
// function of a multi-function device isolates its siblings with ACS in force; a function alone in
// its device has no siblings to reach.
inline bool isolates(const GroupFunction &function) {
  if (!function.express) {
    return false;
  }

  switch (function.type) {
  case PortType::kExpressToPciBridge:
  case PortType::kPciToExpressBridge:
  case PortType::kEventCollector:
    return false;

  case PortType::kRootPort:
  case PortType::kDownstreamPort:
    return detail::acsInForce(function);

  case PortType::kEndpoint:
  case PortType::kLegacyEndpoint:
  case PortType::kUpstreamPort:
  case PortType::kIntegratedEndpoint:
    return !function.multifunction || detail::acsInForce(function);
  }

  return true;
}

// Whether `function` and every bridge above it isolate (Linux's pci_acs_path_enabled).
inline bool isolatesToRoot(const std::vector<GroupFunction> &functions, size_t function) {
  for (auto at = static_cast<int>(function); at >= 0;
       at = functions[static_cast<size_t>(at)].parent) {
    if (!isolates(functions[static_cast<size_t>(at)])) {
      return false;
    }
  }
  return true;
}

// The isolation group of each function: functions share a number exactly when they share a group.
// Numbers are the index of the group's first function, so they are stable for one enumeration.
//
// For each function, as pci_device_group does: requests from behind a bridge to a conventional
// bus carry the bridge's requester, so such a bridge stands in for everything behind it. From
// there, each bridge above that does not isolate the path to the root brings its whole bus into the
// group. And a function that does not isolate its siblings shares a group with every sibling that
// does not isolate either.
inline std::vector<size_t> isolationGroups(const std::vector<GroupFunction> &functions) {
  std::vector<size_t> sets(functions.size());
  std::iota(sets.begin(), sets.end(), size_t{0});

  for (size_t index = 0; index < functions.size(); ++index) {
    // The outermost bridge to a conventional bus above it, if any.
    auto root = index;
    for (auto at = functions[index].parent; at >= 0;
         at = functions[static_cast<size_t>(at)].parent) {
      const auto &bridge = functions[static_cast<size_t>(at)];
      if (!bridge.express || (bridge.type == PortType::kExpressToPciBridge)) {
        root = static_cast<size_t>(at);
      }
    }

    // Up to the first bridge above that isolates everything from there to the root.
    for (auto at = functions[root].parent; at >= 0;
         at = functions[static_cast<size_t>(at)].parent) {
      if (isolatesToRoot(functions, static_cast<size_t>(at))) {
        break;
      }
      root = static_cast<size_t>(at);
    }

    detail::join(sets, index, root);

    const auto &top = functions[root];
    if (top.multifunction && !isolates(top)) {
      for (size_t sibling = 0; sibling < functions.size(); ++sibling) {
        const auto &other = functions[sibling];
        if ((sibling != root) && (other.bus == top.bus) && (other.device == top.device) &&
            !isolates(other)) {
          detail::join(sets, root, sibling);
        }
      }
    }
  }

  std::vector<size_t> groups(functions.size());
  for (size_t index = 0; index < functions.size(); ++index) {
    groups[index] = detail::find(sets, index);
  }
  return groups;
}
} // namespace desktop::pcibus
