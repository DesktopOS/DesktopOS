/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB configuration descriptor tests
 **********************************************************/
#include "configuration.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace desktop::xhci;

// A Realtek RTL8153 adapter's two configurations, rebuilt from the descriptors lsusb lists for one
// (0bda:8153, bcdDevice 30.00): the vendor configuration Linux's r8152 runs, then CDC Ethernet,
// whose data interface has its bulk endpoints only in alternate setting 1. Endpoints carry
// SuperSpeed companions.
const uint8_t kRtl8153Vendor[] = {
    0x09, 0x02, 0x39, 0x00, 0x01, 0x01, 0x00, 0xa0, 0x24,
    // Interface 0: vendor-specific, three endpoints.
    0x09, 0x04, 0x00, 0x00, 0x03, 0xff, 0xff, 0x00, 0x00, 0x07, 0x05, 0x81, 0x02, 0x00, 0x04, 0x00,
    0x06, 0x30, 0x03, 0x00, 0x00, 0x00, 0x07, 0x05, 0x02, 0x02, 0x00, 0x04, 0x00, 0x06, 0x30, 0x03,
    0x00, 0x00, 0x00, 0x07, 0x05, 0x83, 0x03, 0x02, 0x00, 0x08, 0x06, 0x30, 0x00, 0x00, 0x02, 0x00};

const uint8_t kRtl8153Ecm[] = {
    0x09, 0x02, 0x62, 0x00, 0x02, 0x02, 0x00, 0xa0, 0x24,
    // Interface 0: CDC Ethernet's communication interface, with its header, union and Ethernet
    // functional descriptors and its notification endpoint.
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x06, 0x00, 0x05, 0x05, 0x24, 0x00, 0x10, 0x01, 0x05, 0x24,
    0x06, 0x00, 0x01, 0x0d, 0x24, 0x0f, 0x03, 0x00, 0x00, 0x00, 0x00, 0xea, 0x05, 0x00, 0x00, 0x00,
    0x07, 0x05, 0x83, 0x03, 0x10, 0x00, 0x08, 0x06, 0x30, 0x00, 0x00, 0x10, 0x00,
    // Interface 1: the data interface, empty in setting 0 and with its bulk pair in setting 1.
    0x09, 0x04, 0x01, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x09, 0x04, 0x01, 0x01, 0x02, 0x0a, 0x00,
    0x00, 0x04, 0x07, 0x05, 0x81, 0x02, 0x00, 0x04, 0x00, 0x06, 0x30, 0x03, 0x00, 0x00, 0x00, 0x07,
    0x05, 0x02, 0x02, 0x00, 0x04, 0x00, 0x06, 0x30, 0x03, 0x00, 0x00, 0x00};

// A pair shaped like QEMU's usb-net: RNDIS first, then CDC Ethernet, both full-speed.
const uint8_t kRndis[] = {0x09, 0x02, 0x43, 0x00, 0x02, 0x02, 0x00, 0xc0, 0x32, 0x09, 0x04, 0x00,
                          0x00, 0x01, 0x02, 0x02, 0xff, 0x00, 0x05, 0x24, 0x00, 0x10, 0x01, 0x05,
                          0x24, 0x01, 0x00, 0x01, 0x04, 0x24, 0x02, 0x00, 0x05, 0x24, 0x06, 0x00,
                          0x01, 0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01, 0x09, 0x04, 0x01, 0x00,
                          0x02, 0x0a, 0x00, 0x00, 0x00, 0x07, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00,
                          0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00};

const uint8_t kCdc[] = {
    0x09, 0x02, 0x50, 0x00, 0x02, 0x01, 0x00, 0xc0, 0x32, 0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x06,
    0x00, 0x00, 0x05, 0x24, 0x00, 0x10, 0x01, 0x05, 0x24, 0x06, 0x00, 0x01, 0x0d, 0x24, 0x0f, 0x03,
    0x00, 0x00, 0x00, 0x00, 0xea, 0x05, 0x00, 0x00, 0x00, 0x07, 0x05, 0x81, 0x03, 0x10, 0x00, 0x20,
    0x09, 0x04, 0x01, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x09, 0x04, 0x01, 0x01, 0x02, 0x0a, 0x00,
    0x00, 0x00, 0x07, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00, 0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00};

ConfigurationDescription parsed(const uint8_t *bytes, size_t size) {
  ConfigurationDescription configuration;
  auto ok = parseConfiguration(bytes, size, configuration);
  assert(ok);
  (void)ok;
  return configuration;
}

void testVendorConfiguration() {
  auto configuration = parsed(kRtl8153Vendor, sizeof(kRtl8153Vendor));
  assert(configuration.value == 1);
  assert(configuration.attributes == 0xa0);
  assert(configuration.interfaces.size() == 1);
  assert(configuration.firstClass == 0xff);
  const auto &alternate = configuration.interfaces[0].alternates.at(0);
  assert(alternate.endpoints.size() == 3);
  assert(alternate.endpoints[0].address == 0x81 && alternate.endpoints[0].maxPacket == 1024 &&
         alternate.endpoints[0].maxBurst == 3);
  assert(alternate.endpoints[2].transferType() == 3 && alternate.endpoints[2].interval == 8 &&
         alternate.endpoints[2].bytesPerInterval == 2);
  assert(alternate.descriptors.empty());
}

void testCdcEthernet() {
  auto configuration = parsed(kRtl8153Ecm, sizeof(kRtl8153Ecm));
  assert(configuration.value == 2);
  assert(configuration.interfaces.size() == 2);

  const auto &control = configuration.interfaces[0];
  assert(control.number == 0 && control.alternates.size() == 1);
  const auto &controlSetting = control.alternates[0];
  assert(controlSetting.classCode == 2 && controlSetting.subclass == 6);
  assert(controlSetting.endpoints.size() == 1 && controlSetting.endpoints[0].address == 0x83);

  // The three functional descriptors, whole and in order, and none of the endpoint's.
  assert(controlSetting.descriptors.size() == 5 + 5 + 13);
  assert(controlSetting.descriptors[1] == 0x24 && controlSetting.descriptors[2] == 0x00);
  assert(controlSetting.descriptors[7] == 0x06 && controlSetting.descriptors[9] == 0x01);
  assert(controlSetting.descriptors[12] == 0x0f && controlSetting.descriptors[13] == 0x03);

  const auto &data = configuration.interfaces[1];
  assert(data.number == 1 && data.alternates.size() == 2);
  assert(data.alternate(0) && data.alternate(0)->endpoints.empty());
  auto active = data.alternate(1);
  assert(active && active->classCode == 0x0a && active->endpoints.size() == 2);
  assert(active->endpoints[0].address == 0x81 && active->endpoints[1].address == 0x02);
  assert(active->endpoints[1].maxBurst == 3);
  assert(!data.alternate(2));
}

void testChoice() {
  std::vector<ConfigurationDescription> realtek{parsed(kRtl8153Vendor, sizeof(kRtl8153Vendor)),
                                                parsed(kRtl8153Ecm, sizeof(kRtl8153Ecm))};
  assert(chooseConfiguration(0, realtek) == 1);

  // A device that calls itself vendor-specific keeps its first configuration.
  assert(chooseConfiguration(0xff, realtek) == 0);

  // RNDIS first is passed over for CDC Ethernet, as Linux without an RNDIS driver does.
  std::vector<ConfigurationDescription> qemu{parsed(kRndis, sizeof(kRndis)),
                                             parsed(kCdc, sizeof(kCdc))};
  assert(qemu[0].firstClass == 2 && qemu[0].firstProtocol == 0xff);
  assert(chooseConfiguration(2, qemu) == 1);

  // Alone, RNDIS is chosen anyway, and so is a vendor configuration.
  std::vector<ConfigurationDescription> only{parsed(kRndis, sizeof(kRndis))};
  assert(chooseConfiguration(2, only) == 0);
  std::vector<ConfigurationDescription> vendor{parsed(kRtl8153Vendor, sizeof(kRtl8153Vendor))};
  assert(chooseConfiguration(0, vendor) == 0);

  // RNDIS skipped and only a vendor configuration left: that one, not the skipped first.
  std::vector<ConfigurationDescription> skipped{parsed(kRndis, sizeof(kRndis)),
                                                parsed(kRtl8153Vendor, sizeof(kRtl8153Vendor))};
  assert(chooseConfiguration(2, skipped) == 1);
}

void testTruncated() {
  // A descriptor running past the end stops the walk; what came before it stays.
  ConfigurationDescription configuration;
  assert(parseConfiguration(kRtl8153Ecm, 9 + 9 + 5 + 3, configuration));
  assert(configuration.interfaces.size() == 1);
  assert(configuration.interfaces[0].alternates[0].descriptors.size() == 5);

  // A zero-length descriptor would loop forever.
  std::vector<uint8_t> looping(kCdc, kCdc + 18);
  looping.push_back(0);
  looping.push_back(0x24);
  assert(parseConfiguration(looping.data(), looping.size(), configuration));
  assert(configuration.interfaces.size() == 1);

  // Not a configuration descriptor at all.
  assert(!parseConfiguration(kCdc + 9, sizeof(kCdc) - 9, configuration));
}
} // namespace

int main() {
  testVendorConfiguration();
  testCdcEthernet();
  testChoice();
  testTruncated();
  printf("USB configuration tests passed.\n");
  return 0;
}
