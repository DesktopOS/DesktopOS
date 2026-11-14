/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth tests
 *   Desktop Test Suite
 **********************************************************/
#include <arpa/inet.h>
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
#include <cstdlib>
#include <device.capnp.h>
#include <device.rpc.h>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

// Bluetooth against RootCanal, the virtual controller the guest reaches through a virtio console
// port, and the simulated MX Master 3S on it (tools/bluetooth/mouse.py): the driver brings the
// controller up, an active scan hears the mouse, pairing publishes its HID device and HidPointer
// binds it, its reports arrive, and once it sleeps and wakes it connects again under the same
// device. Then its bond outlives the controller being turned off: handed back, it lets the mouse
// connect again without pairing, and forgetting it drops the mouse. Runs where tools/run.py
// started them and named the mouse's control port with btmouse=. See drivers/bluetooth.md.

namespace desktop::bluetooth_test {
namespace {
// Sapphire resets and reads the controller before the driver answers describe.
constexpr int kReadyAttempts = 100;
constexpr auto kReadyInterval = std::chrono::milliseconds(200);
constexpr uint32_t kScanMilliseconds = 4000;

// How long the mouse may take to connect again once it wakes: its directed advertising against the
// driver's slow passive scan
// (drivers/bluetooth.md#mechanism-in-the-driver-policy-in-a-bluetooth-service).
constexpr int kReconnectAttempts = 150;

// The simulated mouse's control connection: a command a line, answered by one line.
class Mouse {
public:
  explicit Mouse(uint16_t port) {
    descriptor_ = socket(AF_INET, SOCK_STREAM, 0);
    timeval limit{10, 0};
    setsockopt(descriptor_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "10.0.2.2", &address.sin_addr);
    if (connect(descriptor_, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
      close(descriptor_);
      descriptor_ = -1;
    }
  }
  ~Mouse() {
    if (descriptor_ >= 0) {
      close(descriptor_);
    }
  }

  bool valid() const { return descriptor_ >= 0; }

  std::string ask(const std::string &command) {
    auto line = command + "\n";
    if (send(descriptor_, line.data(), line.size(), 0) != static_cast<ssize_t>(line.size())) {
      return "error send";
    }
    std::string answer;
    char byte = 0;
    while (recv(descriptor_, &byte, 1, 0) == 1 && byte != '\n') {
      answer += byte;
    }
    return answer;
  }

private:
  int descriptor_ = -1;
};

base::Async<bool> pause(base::Executor &executor) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::milliseconds(100));
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// The pointer device HidPointer made of a published HID device, polled until it binds, or empty.
base::Async<std::string> pointerOf(base::Executor &executor, const std::string &device) {
  for (int attempt = 0; attempt < kReadyAttempts; ++attempt) {
    auto registryChannel = co_await base::openService(executor, "devices");
    if (registryChannel.ok()) {
      base::rpc::Client transport(executor, registryChannel.handles.service.take(),
                                  rpc::DeviceRegistry::kInterfaceId);
      rpc::DeviceRegistry::Client registry(transport);
      transport.start();
      auto request = registry.describeRequest();
      request.setClass("pointer");
      auto described = co_await request.send();
      transport.stop();
      if (described.ok()) {
        for (auto bound : described.results().getDevices()) {
          if (std::string_view(bound.getFirmwareName().cStr()) == device) {
            co_return std::string(bound.getName().cStr());
          }
        }
      }
    }
    (void)co_await pause(executor);
  }
  co_return std::string();
}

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
  std::vector<uint8_t> mouseAddress;
  auto mouseType = ::BluetoothAddressType::PUBLIC;
  if (!scanned.ok()) {
    fail("the scan failed");
  } else {
    bool heard = false;
    for (auto peer : scanned.results().getPeers()) {
      if (std::string_view(peer.getName().cStr()) != "MX Master 3S") {
        continue;
      }
      heard = true;
      auto bytes = peer.getAddress().getBytes();
      mouseAddress.assign(bytes.begin(), bytes.end());
      mouseType = peer.getAddress().getType();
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
  if (mouseAddress.empty()) {
    transport.stop();
    executor.stop();
    co_return;
  }

  // Pairing publishes the mouse's HID device, which HidPointer binds.
  auto pair = controller.pairRequest();
  auto address = pair.initAddress();
  address.setBytes(capnp::Data::Reader(mouseAddress.data(), mouseAddress.size()));
  address.setType(mouseType);
  auto paired = co_await pair.send();
  if (!paired.ok()) {
    fail("pairing with the mouse failed");
    transport.stop();
    executor.stop();
    co_return;
  }

  // The mouse as the driver lists it, or nothing.
  struct Listed {
    bool found = false;
    bool connected = false;
    bool bonded = false;
    std::string device;
    uint64_t reports = 0;
  };
  auto listed = [&]() -> base::Async<Listed> {
    Listed result;
    auto devices = co_await controller.devicesRequest().send();
    if (devices.ok()) {
      for (auto device : devices.results().getDevices()) {
        if (std::string_view(device.getName().cStr()) == "MX Master 3S") {
          result = {true, device.getConnected(), device.getBonded(), device.getDevice().cStr(),
                    device.getReports()};
        }
      }
    }
    co_return result;
  };
  auto mouse = co_await listed();
  if (!mouse.found || !mouse.connected || !mouse.bonded || mouse.device.empty()) {
    fail("the paired mouse is not listed as connected, bonded and published");
  }
  printf("  Paired with the mouse, published as %s.\n", mouse.device.c_str());

  // HidPointer binds the published device, as a pointer.
  auto pointer = co_await pointerOf(executor, mouse.device);
  if (pointer.empty()) {
    fail("no pointer driver bound the mouse's HID device");
  } else {
    printf("  The mouse is %s.\n", pointer.c_str());
  }

  // Reports reach the driver: one from the mouse, then the count moves.
  auto port = static_cast<uint16_t>(atoi(desktop::base::commandLineOption("btmouse")->c_str()));
  Mouse steer(port);
  if (!steer.valid()) {
    fail("the mouse's control port would not connect");
  } else {
    auto state = steer.ask("state");
    if (state != "ok connected=1 encrypted=1 subscribed=1 bonded=1") {
      base::logError("The mouse says: %s", state.c_str());
      fail("the mouse is not connected, encrypted, subscribed and bonded");
    }

    auto reported = [&](uint64_t before) -> base::Async<bool> {
      for (int attempt = 0; attempt < kReadyAttempts; ++attempt) {
        if ((co_await listed()).reports > before) {
          co_return true;
        }
        (void)co_await pause(executor);
      }
      co_return false;
    };
    auto before = (co_await listed()).reports;
    if (steer.ask("report 1 10 -5 1 0") != "ok" || !(co_await reported(before))) {
      fail("the mouse's report did not arrive");
    }

    // Asleep it disconnects; awake it advertises to the bonded host, which connects again.
    if (steer.ask("sleep") != "ok") {
      fail("the mouse would not sleep");
    }
    bool gone = false;
    for (int attempt = 0; !gone && (attempt < kReadyAttempts); ++attempt) {
      gone = !(co_await listed()).connected;
      if (!gone) {
        (void)co_await pause(executor);
      }
    }
    if (!gone) {
      fail("the driver did not see the mouse disconnect");
    }
    if (steer.ask("wake") != "ok") {
      fail("the mouse would not wake");
    }
    bool back = false;
    for (int attempt = 0; !back && (attempt < kReconnectAttempts); ++attempt) {
      back = (co_await listed()).connected;
      if (!back) {
        (void)co_await pause(executor);
      }
    }
    if (!back) {
      fail("the mouse did not connect again once it woke");
    } else {
      auto again = co_await listed();
      if (again.device != mouse.device) {
        fail("the mouse came back under another device");
      }
      before = again.reports;
      if (steer.ask("report 0 3 3 0 0") != "ok" || !(co_await reported(before))) {
        fail("a report after the mouse woke did not arrive");
      }
      printf("  The mouse slept, woke and connected again as %s.\n", again.device.c_str());
    }

    // The bond, as the bluetooth service keeps it.
    auto bonds = co_await controller.bondsRequest().send();
    bool kept = false;
    if (bonds.ok()) {
      for (auto bond : bonds.results().getBonds()) {
        auto bytes = bond.getAddress().getBytes();
        if (std::vector<uint8_t>(bytes.begin(), bytes.end()) != mouseAddress) {
          continue;
        }
        auto key = bond.getPeerLongTermKey();
        kept = bond.hasPeerLongTermKey() && (key.getValue().size() == 16) &&
               key.getSecureConnections() && !key.getEdiv() && !key.getRand();
      }
    }
    if (!kept) {
      fail("the driver gave no LE Secure Connections bond for the mouse");
    }

    // Off loses it all: the link, the device and the bond.
    auto off = controller.setPoweredRequest();
    off.setOn(false);
    if (!(co_await off.send()).ok()) {
      fail("turning the controller off failed");
    }
    auto devices = co_await controller.devicesRequest().send();
    if (!devices.ok() || devices.results().getDevices().size()) {
      fail("the controller kept its devices when turned off");
    }
    if ((co_await controller.describeRequest().send()).status() != SystemCallError::kNotReady) {
      fail("the controller described itself while off");
    }
    bool dropped = false;
    for (int attempt = 0; !dropped && (attempt < kReadyAttempts); ++attempt) {
      dropped = steer.ask("state").starts_with("ok connected=0");
      if (!dropped) {
        (void)co_await pause(executor);
      }
    }
    if (!dropped) {
      fail("the mouse stayed connected to the controller turned off");
    }

    auto on = controller.setPoweredRequest();
    on.setOn(true);
    if (!(co_await on.send()).ok()) {
      fail("turning the controller on failed");
    }
    auto empty = co_await controller.bondsRequest().send();
    if (!empty.ok() || empty.results().getBonds().size()) {
      fail("the controller held bonds when turned on again");
    }

    // Handed back, the bond brings the mouse back without pairing, as a new device.
    if (bonds.ok()) {
      auto restore = controller.restoreRequest();
      restore.setBonds(bonds.results().getBonds());
      if (!(co_await restore.send()).ok()) {
        fail("restoring the mouse's bond failed");
      }
    }
    if (steer.ask("wake") != "ok") {
      fail("the mouse would not wake");
    }
    Listed restored;
    for (int attempt = 0; attempt < kReconnectAttempts; ++attempt) {
      restored = co_await listed();
      if (restored.connected && !restored.device.empty()) {
        break;
      }
      (void)co_await pause(executor);
    }
    if (!restored.connected || restored.device.empty() || !restored.bonded) {
      fail("the mouse did not connect with its restored bond");
    } else {
      if (steer.ask("state") != "ok connected=1 encrypted=1 subscribed=1 bonded=1") {
        fail("the mouse is not encrypted and subscribed with its restored bond");
      }
      if ((co_await pointerOf(executor, restored.device)).empty()) {
        fail("no pointer driver bound the mouse's device after its bond was restored");
      }
      before = restored.reports;
      if (steer.ask("report 0 -2 2 0 0") != "ok" || !(co_await reported(before))) {
        fail("a report after the bond was restored did not arrive");
      }
      printf("  Turned off and on, the controller took the mouse's bond back, and the mouse "
             "connected as %s.\n",
             restored.device.c_str());
    }

    // Forgotten, the mouse is disconnected, its device withdrawn and its bond gone, which a
    // pending wait for the bonds hears.
    auto generation = co_await controller.bondsRequest().send();
    auto forget = controller.forgetRequest();
    auto forgotten = forget.initAddress();
    forgotten.setBytes(capnp::Data::Reader(mouseAddress.data(), mouseAddress.size()));
    forgotten.setType(mouseType);
    if (!(co_await forget.send()).ok()) {
      fail("forgetting the mouse failed");
    }
    if (generation.ok()) {
      auto waited = controller.bondsRequest();
      waited.setSince(generation.results().getGeneration());
      auto changed = co_await waited.send();
      if (!changed.ok() || changed.results().getBonds().size()) {
        fail("the mouse's bond outlived forgetting it");
      }
    }
    if ((co_await listed()).found) {
      fail("the forgotten mouse is still listed");
    }
    bool released = false;
    for (int attempt = 0; !released && (attempt < kReadyAttempts); ++attempt) {
      released = steer.ask("state").starts_with("ok connected=0");
      if (!released) {
        (void)co_await pause(executor);
      }
    }
    if (!released) {
      fail("the forgotten mouse stayed connected");
    } else {
      printf("  Forgotten, the mouse was disconnected and its bond dropped.\n");
    }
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
