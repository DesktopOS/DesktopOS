/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth tests
 *   Desktop Test Suite
 **********************************************************/
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <bluetooth.capnp.h>
#include <bluetooth.rpc.h>
#include <chrono>
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <string>
#include <string_view>

// Bluetooth against RootCanal, the virtual controller the guest reaches through a virtio console
// port, and the simulated MX Master 3S on it (tools/bluetooth/mouse.py): the driver brings the
// controller up, and an active scan hears the mouse advertising. Runs where tools/run.py started
// them and named the mouse's control port with btmouse=. See drivers/bluetooth.md.

namespace desktop::bluetooth_test {
namespace {
// Sapphire resets and reads the controller before the driver answers describe.
constexpr int kReadyAttempts = 100;
constexpr auto kReadyInterval = std::chrono::milliseconds(200);
constexpr uint32_t kScanMilliseconds = 4000;

base::Task exercise(base::Executor &executor, int &failures) {
  auto fail = [&](const char *what) {
    base::logError("Bluetooth check failed: %s.", what);
    ++failures;
  };

  auto service = co_await base::openService(executor, "devices");
  if (!service.ok()) {
    fail("the device registry would not open");
    executor.stop();
    co_return;
  }
  base::rpc::Client registryTransport(executor, service.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();

  // The console port is published once the console names it, so the controller can appear after
  // the suite starts.
  std::string name;
  for (int attempt = 0; name.empty() && (attempt < kReadyAttempts); ++attempt) {
    auto request = registry.listRequest();
    request.setClass("bluetooth");
    auto listed = co_await request.send();
    if (listed.ok() && listed.results().getDevices().size()) {
      name = listed.results().getDevices()[0].cStr();
      break;
    }
    auto timer = base::Timer::create();
    timer.setAfter(kReadyInterval);
    (void)co_await base::Awaitable(executor, timer.handle());
  }
  if (name.empty()) {
    fail("no Bluetooth controller was bound");
    registryTransport.stop();
    executor.stop();
    co_return;
  }

  auto open = registry.openRequest();
  open.setName(name.c_str());
  auto opened = co_await open.send();
  registryTransport.stop();
  if (!opened.ok()) {
    fail("the controller would not open");
    executor.stop();
    co_return;
  }
  base::rpc::Client transport(executor, opened.handles.device.take(), rpc::Bluetooth::kInterfaceId);
  rpc::Bluetooth::Client controller(transport);
  transport.start();

  bool ready = false;
  for (int attempt = 0; attempt < kReadyAttempts; ++attempt) {
    auto described = co_await controller.describeRequest().send();
    if (described.ok()) {
      auto address = described.results().getAddress().getBytes();
      auto anyBit = false;
      for (auto byte : address) {
        anyBit = anyBit || byte;
      }
      if ((address.size() != 6) || !anyBit) {
        fail("the controller has no address");
      }
      if (!described.results().getLowEnergy()) {
        fail("the controller does not support LE");
      }
      printf("  %s is up: HCI version %u%s%s.\n", name.c_str(), described.results().getVersion(),
             described.results().getLowEnergy() ? ", LE" : "",
             described.results().getClassic() ? ", BR/EDR" : "");
      ready = true;
      break;
    }
    if (described.status() != SystemCallError::kNotReady) {
      fail("describing the controller failed");
      break;
    }
    auto timer = base::Timer::create();
    timer.setAfter(kReadyInterval);
    (void)co_await base::Awaitable(executor, timer.handle());
  }
  if (!ready) {
    fail("the controller did not come up");
    transport.stop();
    executor.stop();
    co_return;
  }

  auto scan = controller.scanRequest();
  scan.setMilliseconds(kScanMilliseconds);
  auto scanned = co_await scan.send();
  if (!scanned.ok()) {
    fail("the scan failed");
  } else {
    bool heard = false;
    for (auto peer : scanned.results().getPeers()) {
      if (std::string_view(peer.getName().cStr()) != "MX Master 3S") {
        continue;
      }
      heard = true;
      if (peer.getAppearance() != 0x03c2) {
        fail("the mouse did not advertise its appearance");
      }
      if (!peer.getConnectable()) {
        fail("the mouse is not connectable");
      }
      if (peer.getAddress().getType() != ::BluetoothAddressType::RANDOM) {
        fail("the mouse's static address is not random");
      }
    }
    if (!heard) {
      fail("the scan did not hear the mouse");
    }
    printf("  A scan heard %u peer(s)%s.\n", scanned.results().getPeers().size(),
           heard ? ", the mouse among them" : "");
  }

  transport.stop();
  executor.stop();
}
} // namespace
} // namespace desktop::bluetooth_test

int useBluetooth() {
  if (!desktop::base::commandLineOption("btmouse")) {
    return 0;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  executor.spawn(desktop::bluetooth_test::exercise(executor, failures));
  executor.run();
  executor.drain();
  return failures;
}
