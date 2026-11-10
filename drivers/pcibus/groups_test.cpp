/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI isolation group tests
 *   Desktop PCI Bus Driver
 **********************************************************/
#include "groups.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

// The HP EliteBook 745 G6's functions, as Linux 7.2's lspci described them on 2026-11-09
// (tools/capture-iommu-linux.sh): which have a PCI Express capability and of what type, which are
// multi-function, and what ACS offers. Each control is what PciBus leaves in force, which is
// whatever kAcsEnabled bits the capability offers. Linux formed IOMMU groups from the same
// registers, with the same bits in force but translation blocking, which grouping does not read.
namespace {
using desktop::pcibus::GroupFunction;
using desktop::pcibus::PortType;
using namespace desktop::pcibus;

int failures = 0;

void check(bool condition, const std::string &message) {
  if (!condition) {
    fprintf(stderr, "PCI isolation groups: %s\n", message.c_str());
    ++failures;
  }
}

std::string name(const GroupFunction &function) {
  char text[16];
  snprintf(text, sizeof(text), "%02x:%02x.%u", function.bus, function.device, function.function);
  return text;
}

GroupFunction conventional(uint8_t bus, uint8_t device, uint8_t function, bool multifunction) {
  GroupFunction found;
  found.bus = bus;
  found.device = device;
  found.function = function;
  found.multifunction = multifunction;
  return found;
}

GroupFunction express(uint8_t bus, uint8_t device, uint8_t function, PortType type,
                      bool multifunction, int parent) {
  auto found = conventional(bus, device, function, multifunction);
  found.express = true;
  found.type = type;
  found.parent = parent;
  return found;
}

GroupFunction withAcs(GroupFunction function, uint16_t offered) {
  function.acs = true;
  function.acsCapabilities = offered;
  function.acsControl = offered & kAcsEnabled;
  return function;
}

size_t indexOf(const std::vector<GroupFunction> &functions, const char *wanted) {
  for (size_t index = 0; index < functions.size(); ++index) {
    if (name(functions[index]) == wanted) {
      return index;
    }
  }
  fprintf(stderr, "PCI isolation groups: no function %s\n", wanted);
  exit(1);
}

// That the functions named are a whole group: they share one, and no other function is in it.
void group(const std::vector<GroupFunction> &functions, const std::vector<size_t> &groups,
           std::initializer_list<const char *> members) {
  auto first = groups[indexOf(functions, *members.begin())];
  for (auto member : members) {
    check(groups[indexOf(functions, member)] == first,
          std::string(member) + " is not grouped with " + *members.begin());
  }

  for (size_t index = 0; index < functions.size(); ++index) {
    if (groups[index] != first) {
      continue;
    }
    auto listed = false;
    for (auto member : members) {
      listed = listed || (name(functions[index]) == member);
    }
    check(listed, name(functions[index]) + " is grouped with " + *members.begin());
  }
}

std::vector<GroupFunction> laptop() {
  // The root ports' ACS (lspci: SrcValid+ TransBlk+ ReqRedir+ CmpltRedir+ UpstreamFwd+
  // DirectTrans+), and the internal bridge's to the GPU's bus (SrcValid+ TransBlk+ only).
  constexpr uint16_t kRootPortAcs = kAcsSourceValidation | kAcsTranslationBlocking |
                                    kAcsRequestRedirect | kAcsCompletionRedirect |
                                    kAcsUpstreamForwarding | (1u << 6);
  constexpr uint16_t kInternalBridgeAcs = kAcsSourceValidation | kAcsTranslationBlocking;

  std::vector<GroupFunction> functions;
  functions.push_back(conventional(0, 0x00, 0, true));
  functions.push_back(conventional(0, 0x00, 2, true));
  functions.push_back(conventional(0, 0x01, 0, true));
  int ethernetPort = static_cast<int>(functions.size());
  functions.push_back(withAcs(express(0, 0x01, 3, PortType::kRootPort, true, -1), kRootPortAcs));
  int wirelessPort = static_cast<int>(functions.size());
  functions.push_back(withAcs(express(0, 0x01, 4, PortType::kRootPort, true, -1), kRootPortAcs));
  int diskPort = static_cast<int>(functions.size());
  functions.push_back(withAcs(express(0, 0x01, 7, PortType::kRootPort, true, -1), kRootPortAcs));
  functions.push_back(conventional(0, 0x08, 0, true));
  int gpuBridge = static_cast<int>(functions.size());
  functions.push_back(
      withAcs(express(0, 0x08, 1, PortType::kRootPort, true, -1), kInternalBridgeAcs));
  functions.push_back(conventional(0, 0x14, 0, true));
  functions.push_back(conventional(0, 0x14, 3, true));
  for (uint8_t function = 0; function < 8; ++function) {
    functions.push_back(conventional(0, 0x18, function, true));
  }

  for (uint8_t function = 0; function < 5; ++function) {
    functions.push_back(express(1, 0, function, PortType::kEndpoint, true, ethernetPort));
  }
  functions.push_back(express(2, 0, 0, PortType::kEndpoint, false, wirelessPort));
  functions.push_back(express(3, 0, 0, PortType::kEndpoint, false, diskPort));

  // The GPU's ACS capability offers nothing, so nothing it would control lets a request through.
  functions.push_back(withAcs(express(4, 0, 0, PortType::kLegacyEndpoint, true, gpuBridge), 0));
  functions.push_back(express(4, 0, 1, PortType::kLegacyEndpoint, true, gpuBridge));
  for (uint8_t function = 2; function < 8; ++function) {
    functions.push_back(express(4, 0, function, PortType::kEndpoint, true, gpuBridge));
  }
  return functions;
}
} // namespace

int main() {
  auto functions = laptop();
  auto groups = isolationGroups(functions);

  // Linux's groups.
  group(functions, groups, {"00:01.0"});
  group(functions, groups, {"00:01.3"});
  group(functions, groups, {"00:01.4"});
  group(functions, groups, {"00:01.7"});
  group(functions, groups, {"00:08.0"});
  group(functions, groups, {"00:08.1"});
  group(functions, groups, {"00:14.0", "00:14.3"});
  group(functions, groups,
        {"00:18.0", "00:18.1", "00:18.2", "00:18.3", "00:18.4", "00:18.5", "00:18.6", "00:18.7"});
  group(functions, groups, {"01:00.0", "01:00.1", "01:00.2", "01:00.3", "01:00.4"});
  group(functions, groups, {"02:00.0"});
  group(functions, groups, {"03:00.0"});
  group(functions, groups, {"04:00.0"});
  group(functions, groups,
        {"04:00.1", "04:00.2", "04:00.3", "04:00.4", "04:00.5", "04:00.6", "04:00.7"});

  // Outside every IOMMU group Linux made, since IVRS covers neither: the root complex and the IOMMU
  // itself, two conventional functions of one device.
  group(functions, groups, {"00:00.0", "00:00.2"});

  // With the root ports' ACS left off, nothing stops the Ethernet, Wi-Fi and NVMe functions
  // reaching one another through the root complex's ports, which are functions of one device.
  for (auto &function : functions) {
    if (function.type == PortType::kRootPort) {
      function.acsControl = 0;
    }
  }
  groups = isolationGroups(functions);
  group(functions, groups,
        {"00:01.0", "00:01.3", "00:01.4", "00:01.7", "01:00.0", "01:00.1", "01:00.2", "01:00.3",
         "01:00.4", "02:00.0", "03:00.0"});
  group(functions, groups,
        {"00:08.0", "00:08.1", "04:00.0", "04:00.1", "04:00.2", "04:00.3", "04:00.4", "04:00.5",
         "04:00.6", "04:00.7"});

  // A conventional bus behind a bridge from PCI Express: the bridge stands in for its functions,
  // whose requests carry its requester, and isolates nothing, so they share a group with it and
  // with nothing above the root port that isolates them.
  std::vector<GroupFunction> legacy;
  legacy.push_back(withAcs(express(0, 1, 0, PortType::kRootPort, false, -1),
                           kAcsSourceValidation | kAcsRequestRedirect | kAcsCompletionRedirect |
                               kAcsUpstreamForwarding));
  legacy.push_back(express(1, 0, 0, PortType::kExpressToPciBridge, false, 0));
  legacy.push_back(conventional(2, 3, 0, false));
  legacy.back().parent = 1;
  legacy.push_back(conventional(2, 4, 0, false));
  legacy.back().parent = 1;
  groups = isolationGroups(legacy);
  group(legacy, groups, {"00:01.0"});
  group(legacy, groups, {"01:00.0", "02:03.0", "02:04.0"});

  if (failures) {
    return 1;
  }
  return 0;
}
