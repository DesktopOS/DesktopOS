/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB configuration descriptors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// A configuration descriptor and what follows it (USB 2.0, 9.6.3), as Xhci reads one from a device:
// its interfaces, each alternate setting of each, their endpoints, and the class- and
// vendor-specific descriptors a class driver reads, such as CDC's functional descriptors and HID's
// class descriptor. Pure layout, so the build machine tests it against what devices sent.
namespace desktop::xhci {
struct EndpointDescription {
  uint8_t address = 0;
  uint8_t attributes = 0;
  uint16_t maxPacket = 0;
  uint8_t mult = 0;
  uint8_t interval = 0;

  // From the SuperSpeed companion descriptor that follows the endpoint's, if one does.
  uint8_t maxBurst = 0;
  uint16_t bytesPerInterval = 0;

  unsigned transferType() const { return attributes & 3; }
};

struct AlternateDescription {
  uint8_t setting = 0;
  uint8_t classCode = 0;
  uint8_t subclass = 0;
  uint8_t protocol = 0;
  std::vector<EndpointDescription> endpoints;

  // Every descriptor between this interface descriptor and the next, in order, except endpoint
  // descriptors and their SuperSpeed companions, which `endpoints` holds, and interface
  // association descriptors, which belong to the interfaces after them.
  std::vector<uint8_t> descriptors;
};

struct InterfaceDescription {
  uint8_t number = 0;

  // In the order the configuration lists them, which puts setting 0 first in every device seen.
  std::vector<AlternateDescription> alternates;

  // Setting `setting`, or null if the interface has none.
  const AlternateDescription *alternate(uint8_t setting) const;
};

struct ConfigurationDescription {
  uint8_t value = 0;
  uint8_t attributes = 0;

  // In the order their first alternate setting appears.
  std::vector<InterfaceDescription> interfaces;

  // The class of the first interface listed, which is how Linux tells configurations apart, and
  // whether there was one.
  bool hasInterface = false;
  uint8_t firstClass = 0;
  uint8_t firstSubclass = 0;
  uint8_t firstProtocol = 0;
};

// Parses `size` bytes starting with a configuration descriptor. A descriptor that runs past the end
// ends the walk, as does one shorter than its own header; what was read before it is kept. False if
// the bytes do not start with a configuration descriptor.
bool parseConfiguration(const uint8_t *bytes, size_t size, ConfigurationDescription &out);

// Which of a device's configurations to select, by index, as Linux's usb_choose_configuration
// chooses without a driver of its own for the device: the first whose first interface is not
// vendor-specific, skipping a first configuration that is only Microsoft's RNDIS or ActiveSync
// when there are others, and otherwise the first. Linux's power budget check is left out. A
// Realtek RTL8153 adapter thus runs its CDC Ethernet configuration rather than its vendor one, as
// QEMU's usb-net runs CDC rather than RNDIS.
size_t chooseConfiguration(uint8_t deviceClass,
                           const std::vector<ConfigurationDescription> &configurations);
} // namespace desktop::xhci
