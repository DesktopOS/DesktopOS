/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB configuration descriptors
 *   Desktop Drivers
 **********************************************************/
#include "configuration.h"

#include <optional>

namespace desktop::xhci {
namespace {
constexpr uint8_t kDescriptorConfiguration = 2;
constexpr uint8_t kDescriptorInterface = 4;
constexpr uint8_t kDescriptorEndpoint = 5;
constexpr uint8_t kDescriptorInterfaceAssociation = 11;
constexpr uint8_t kDescriptorSsCompanion = 48;

constexpr uint8_t kClassCommunication = 0x02;
constexpr uint8_t kClassWireless = 0xe0;
constexpr uint8_t kClassMiscellaneous = 0xef;
constexpr uint8_t kClassVendor = 0xff;

uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }

// Microsoft's RNDIS: an ACM interface with a vendor protocol (Linux's is_rndis), or the wireless
// controller class's RNDIS subclass and protocol.
bool isRndis(const ConfigurationDescription &configuration) {
  return (configuration.firstClass == kClassCommunication && configuration.firstSubclass == 2 &&
          configuration.firstProtocol == 0xff) ||
         (configuration.firstClass == kClassWireless && configuration.firstSubclass == 1 &&
          configuration.firstProtocol == 3);
}

// ActiveSync, which the same phones offer beside RNDIS (Linux's is_activesync).
bool isActiveSync(const ConfigurationDescription &configuration) {
  return configuration.firstClass == kClassMiscellaneous && configuration.firstSubclass == 1 &&
         configuration.firstProtocol == 1;
}
} // namespace

const AlternateDescription *InterfaceDescription::alternate(uint8_t setting) const {
  for (const auto &candidate : alternates) {
    if (candidate.setting == setting) {
      return &candidate;
    }
  }
  return nullptr;
}

bool parseConfiguration(const uint8_t *bytes, size_t size, ConfigurationDescription &out) {
  out = {};
  if ((size < 9) || (bytes[0] < 9) || (bytes[1] != kDescriptorConfiguration)) {
    return false;
  }
  out.value = bytes[5];
  out.attributes = bytes[7];

  AlternateDescription *current = nullptr;
  EndpointDescription *previous = nullptr;
  for (size_t at = bytes[0]; at + 2 <= size;) {
    auto length = static_cast<size_t>(bytes[at]);
    auto type = bytes[at + 1];
    if ((length < 2) || (at + length > size)) {
      break;
    }

    if ((type == kDescriptorInterface) && (length >= 9)) {
      auto number = bytes[at + 2];
      InterfaceDescription *interface = nullptr;
      for (auto &candidate : out.interfaces) {
        if (candidate.number == number) {
          interface = &candidate;
        }
      }
      if (!interface) {
        interface = &out.interfaces.emplace_back();
        interface->number = number;
      }
      current = &interface->alternates.emplace_back();
      current->setting = bytes[at + 3];
      current->classCode = bytes[at + 5];
      current->subclass = bytes[at + 6];
      current->protocol = bytes[at + 7];
      previous = nullptr;
      if (!out.hasInterface) {
        out.hasInterface = true;
        out.firstClass = current->classCode;
        out.firstSubclass = current->subclass;
        out.firstProtocol = current->protocol;
      }
    } else if ((type == kDescriptorEndpoint) && (length >= 7)) {
      if (current) {
        auto &endpoint = current->endpoints.emplace_back();
        endpoint.address = bytes[at + 2];
        endpoint.attributes = bytes[at + 3];
        auto maximum = read16(bytes + at + 4);
        endpoint.maxPacket = maximum & 0x7ff;
        endpoint.mult = static_cast<uint8_t>((maximum >> 11) & 3);
        endpoint.interval = bytes[at + 6];
        previous = &endpoint;
      }
    } else if ((type == kDescriptorSsCompanion) && (length >= 6)) {
      if (previous) {
        previous->maxBurst = bytes[at + 2];
        previous->mult = bytes[at + 3] & 3;
        previous->bytesPerInterval = read16(bytes + at + 4);
      }
    } else if (type != kDescriptorInterfaceAssociation) {
      if (current) {
        current->descriptors.insert(current->descriptors.end(), bytes + at, bytes + at + length);
      }
    }
    at += length;
  }
  return true;
}

size_t chooseConfiguration(uint8_t deviceClass,
                           const std::vector<ConfigurationDescription> &configurations) {
  // With every one vendor-specific, the first not skipped, as Linux takes it.
  std::optional<size_t> first;
  for (size_t index = 0; index < configurations.size(); ++index) {
    const auto &configuration = configurations[index];
    if ((index == 0) && (configurations.size() > 1) &&
        (isRndis(configuration) || isActiveSync(configuration))) {
      continue;
    }
    if ((deviceClass != kClassVendor) && configuration.hasInterface &&
        (configuration.firstClass != kClassVendor)) {
      return index;
    }
    if (!first) {
      first = index;
    }
  }
  return first.value_or(0);
}
} // namespace desktop::xhci
