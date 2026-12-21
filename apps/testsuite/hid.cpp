/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID devices for programs
 *   Desktop Test Suite
 **********************************************************/
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// Programs reach HID devices by their `hid` names, beside the class drivers bound to them
// (drivers/i2c.md#programs). Every function the machine has is opened as a program opens one: a
// function with a keyboard's, a pointer's, a digitizer's or a system control's collection says its
// input and output are withheld and refuses them, and every function refuses a report ID it does
// not have. The test media's USB keyboard, tablet and mouse (--hardware on aarch64) are all
// withheld, and the virtio sets publish no HID device but the Bluetooth mouse; the mouse's vendor
// collection, which is not withheld, is read and written in useBluetooth.
namespace desktop::hid_test {
namespace {
// Whether the system withholds a collection's input and output, by the rule drivers/hid/report.h
// states, restated here so the test checks the driver rather than itself.
bool withheld(uint16_t page, uint16_t usage) {
  if ((page == 0x07) || (page == 0x0d)) {
    return true;
  }
  return (page == 0x01) &&
         ((usage == 0x01) || (usage == 0x02) || (usage == 0x06) || (usage == 0x07) ||
          ((usage >= 0x80) && (usage <= 0x8f)) || ((usage >= 0xa0) && (usage <= 0xb7)));
}

// A report ID no function of the test media's devices has.
constexpr uint8_t kAbsentReport = 0xfe;

base::Task exercise(base::Executor &executor, int &failures) {
  auto fail = [&](const std::string &name, const char *what) {
    base::logError("HID device %s: %s.", name.c_str(), what);
    ++failures;
  };

  auto service = co_await base::openService(executor, "devices");
  if (!service.ok()) {
    base::logError("The device registry would not open.");
    ++failures;
    executor.stop();
    co_return;
  }
  base::rpc::Client registryTransport(executor, service.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto describe = registry.describeRequest();
  describe.setClass("hid");
  auto described = co_await describe.send();
  if (!described.ok()) {
    base::logError("Describing the hid class failed with %ld.",
                   static_cast<long>(described.status()));
    ++failures;
    registryTransport.stop();
    executor.stop();
    co_return;
  }

  unsigned checked = 0;
  unsigned held = 0;
  for (auto summary : described.results().getDevices()) {
    std::string name = summary.getName().cStr();
    std::string firmwareName = summary.getFirmwareName().cStr();
    auto expectWithheld = false;
    unsigned collections = 0;
    for (auto identifier : summary.getIdentifiers()) {
      std::string_view text = identifier.cStr();
      constexpr std::string_view kCollection = "hid-collection:";
      if (!text.starts_with(kCollection) || (text.size() < kCollection.size() + 9)) {
        continue;
      }
      auto page = static_cast<uint16_t>(
          strtoul(std::string(text.substr(kCollection.size(), 4)).c_str(), nullptr, 16));
      auto usage = static_cast<uint16_t>(
          strtoul(std::string(text.substr(kCollection.size() + 5, 4)).c_str(), nullptr, 16));
      expectWithheld = expectWithheld || withheld(page, usage);
      ++collections;
    }

    auto open = registry.openRequest();
    open.setName(name.c_str());
    auto opened = co_await open.send();
    if (!opened.ok()) {
      fail(name, "it would not open");
      continue;
    }
    base::rpc::Client transport(executor, opened.handles.device.take(),
                                rpc::HidDevice::kInterfaceId);
    rpc::HidDevice::Client device(transport);
    transport.start();

    auto about = co_await device.describeRequest().send();
    if (!about.ok()) {
      fail(name, "describe failed");
      transport.stop();
      continue;
    }
    auto results = about.results();
    std::string whole = results.getDevice().cStr();
    if (whole.empty() || !(firmwareName == whole || firmwareName.starts_with(whole + "/"))) {
      fail(name, "its device is not the name its functions are published under");
    }
    if (results.getCollections().size() != collections) {
      fail(name, "it lists other collections than it was published with");
    }
    if (results.getBus() == ::HidBus::UNKNOWN) {
      fail(name, "its bus is unknown");
    }
    if ((results.getBoot() == ::HidBoot::UNKNOWN) == (results.getBus() == ::HidBus::USB)) {
      fail(name, "only a USB interface says whether it is a boot interface");
    }
    if (results.getWithheld() != expectWithheld) {
      fail(name, expectWithheld ? "it is not withheld" : "it is withheld");
    }

    auto feature = device.getFeatureRequest();
    feature.setReportId(kAbsentReport);
    if ((co_await feature.send()).status() != SystemCallError::kAccessDenied) {
      fail(name, "a feature report it does not have was not refused");
    }
    if (results.getWithheld()) {
      ++held;
      auto read = device.readRequest();
      read.setCount(1);
      if ((co_await read.send()).status() != SystemCallError::kAccessDenied) {
        fail(name, "its withheld input was read");
      }
      auto output = device.setOutputRequest();
      output.setReportId(0);
      output.initReport(1);
      if ((co_await output.send()).status() != SystemCallError::kAccessDenied) {
        fail(name, "a withheld output report was sent");
      }
    }
    auto boot = results.getBoot();
    printf("  %s is %s, %s%s%s.\n", name.c_str(), firmwareName.c_str(),
           results.getName().size() ? results.getName().cStr() : "unnamed",
           results.getWithheld() ? ", withheld" : "",
           boot == ::HidBoot::KEYBOARD ? ", a boot keyboard"
           : boot == ::HidBoot::MOUSE  ? ", a boot mouse"
                                       : "");
    transport.stop();
    ++checked;
  }
  printf("  Opened %u HID function(s) as a program, %u withheld.\n", checked, held);

  registryTransport.stop();
  executor.stop();
}
} // namespace
} // namespace desktop::hid_test

int useHidDevices() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  executor.spawn(desktop::hid_test::exercise(executor, failures));
  executor.run();
  executor.drain();
  return failures;
}
