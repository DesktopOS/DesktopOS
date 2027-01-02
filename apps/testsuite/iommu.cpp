/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   IOMMU tests
 *   Desktop Test Suite
 **********************************************************/
#include <base/commandline.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <chrono>
#include <device.rpc.h>
#include <iommutest.rpc.h>
#include <string>
#include <thread>

// What QEMU's iommu-testdev found when drivers/iommutest made it write through the IOMMU in front
// of it: that a write to memory allocated for the device lands, and that one anywhere else is
// refused and counted against the device. Runs when tools/run.py added the device with --iommu,
// which it says with iommutest=required; see kernel/iommu.md.
namespace desktop {
int testIommu();
int testIommuHolding();

namespace {
// The name the iommu-testdev is bound under, or empty while it has no driver.
std::string boundName(rpc::DeviceRegistry::Client &devices) {
  auto request = devices.describeRequest();
  request.setClass("iommu-test");
  auto described = request.send().wait();
  if (described.ok()) {
    for (auto device : described.results().getDevices()) {
      return device.getName().cStr();
    }
  }

  return {};
}

// Waits for the iommu-testdev to be bound under another name than `before`, which is empty for the
// first time. Empty, logged, if it is not. Polled, since a device whose driver ended leaves and
// comes back in two steps a watch could see as one.
std::string waitForName(rpc::DeviceRegistry::Client &devices, const std::string &before) {
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    auto now = boundName(devices);
    if (!now.empty() && (now != before)) {
      return now;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  base::logError("IOMMU: the iommu-testdev, %s before, was not bound%s.",
                 before.empty() ? "not bound" : before.c_str(), before.empty() ? "" : " again");
  return {};
}

// Ends the driver with the device holding work (IommuTest.abandon, then end) and waits for the
// device to be bound again, which a new name shows. Returns the address the device was left, or
// zero, logged, if either step failed.
uint64_t abandon(rpc::DeviceRegistry::Client &devices, bool pending) {
  auto before = boundName(devices);
  auto opened = base::openService("iommutest");
  if (before.empty() || !opened.ok()) {
    base::logError("IOMMU held memory: the iommu-testdev was %s, and its driver %s.",
                   before.empty() ? "not bound" : before.c_str(),
                   opened.ok() ? "could be opened" : "could not be opened");
    return 0;
  }

  uint64_t address = 0;
  {
    base::rpc::Client transport(opened.handles.service.take(), rpc::IommuTest::kInterfaceId);
    rpc::IommuTest::Client tester(transport);
    auto request = tester.abandonRequest();
    request.setPending(pending);
    auto abandoned = request.send().wait();
    if (!abandoned.ok()) {
      base::logError("IOMMU held memory: the driver did not answer abandon: %ld.",
                     static_cast<long>(abandoned.status()));
      return 0;
    }
    address = abandoned.results().getAddress();

    // Never answered: the process ends instead.
    if (tester.endRequest().send().wait().ok()) {
      base::logError("IOMMU held memory: the driver answered the call that ends it.");
      return 0;
    }
  }

  return waitForName(devices, before).empty() ? 0 : address;
}

// What IommuTest.write found, and whether the driver answered it at all.
struct Written {
  bool answered = false;
  bool refused = false;
  bool faulted = false;
};

// Has the device write at `address` through the driver bound now.
Written write(uint64_t address) {
  Written written;
  auto opened = base::openService("iommutest");
  if (!opened.ok()) {
    return written;
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::IommuTest::kInterfaceId);
  rpc::IommuTest::Client tester(transport);
  auto request = tester.writeRequest();
  request.setAddress(address);
  auto response = request.send().wait();
  if (response.ok()) {
    written.answered = true;
    written.refused = response.results().getRefused();
    written.faulted = response.results().getFaulted();
  }

  return written;
}
} // namespace

int testIommu() {
  if (base::commandLineOption("iommutest") != "required") {
    return 0;
  }

  // The suite may start before the device's driver has.
  auto registry = base::openService("devices");
  if (!registry.ok()) {
    base::logError("IOMMU: \"devices\" could not be opened.");
    return 1;
  }
  base::rpc::Client registryTransport(registry.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(registryTransport);
  if (waitForName(devices, "").empty()) {
    return 1;
  }

  auto opened = base::openService("iommutest");
  if (!opened.ok()) {
    base::logError("IOMMU: the iommu-testdev driver could not be opened.");
    return 1;
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::IommuTest::kInterfaceId);
  rpc::IommuTest::Client tester(transport);
  auto checked = tester.checkRequest().send().wait();
  if (!checked.ok()) {
    base::logError("IOMMU: the iommu-testdev driver did not run its checks.");
    return 1;
  }

  auto failures = 0;
  if (!checked.results().getTranslated()) {
    base::logError("IOMMU: the iommu-testdev is not translated.");
    ++failures;
  }

  for (auto failure : checked.results().getFailures()) {
    base::logError("IOMMU: %s.", failure.cStr());
    ++failures;
  }

  return failures;
}

// That memory a driver had stays its device's after the driver ends, until a later driver says
// bind reset the device: the Device Manager keeps the ended driver's record of the device until
// then. The driver is ended twice, first leaving the device a write pending, which its successor
// leaves alone, and then leaving it idle, which its successor resets. Runs when the iommu-testdev
// is translated; see drivers/README.md#when-a-driver-ends.
int testIommuHolding() {
  if (base::commandLineOption("iommutest") != "required") {
    return 0;
  }

  auto opened = base::openService("devices");
  if (!opened.ok()) {
    base::logError("IOMMU held memory: \"devices\" could not be opened.");
    return 1;
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(transport);

  auto first = abandon(devices, true);
  if (!first) {
    return 1;
  }

  auto failures = 0;
  auto held = write(first);
  if (!held.answered || held.refused || held.faulted) {
    base::logError("IOMMU held memory: a write to memory an ended driver had, before any driver "
                   "reset the device, was %s.",
                   !held.answered ? "not made"
                   : held.refused ? "refused"
                                  : "counted as a fault");
    ++failures;
  }

  auto second = abandon(devices, false);
  if (!second) {
    return failures + 1;
  }

  for (auto address : {first, second}) {
    auto released = write(address);
    if (!released.answered || !released.refused || !released.faulted) {
      base::logError("IOMMU held memory: a write to memory an ended driver had at %llx, after the "
                     "next driver reset the device, was %s.",
                     static_cast<unsigned long long>(address),
                     !released.answered  ? "not made"
                     : !released.refused ? "not refused"
                                         : "refused without a fault counted");
      ++failures;
    }
  }

  return failures;
}
} // namespace desktop
