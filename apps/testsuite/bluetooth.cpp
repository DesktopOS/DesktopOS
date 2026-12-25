/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth tests
 *   Desktop Test Suite
 **********************************************************/
#include "../microphone/recording.h"
#include "peripheral.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <baritem.capnp.h>
#include <baritem.rpc.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/power.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <bluetooth.capnp.h>
#include <bluetooth.rpc.h>
#include <bluetoothdevices.capnp.h>
#include <bluetoothdevices.rpc.h>
#include <bluetoothpasskeys.capnp.h>
#include <bluetoothpasskeys.rpc.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <memory>
#include <netinet/in.h>
#include <optional>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window/media.h>

// Bluetooth against RootCanal, the virtual controller the guest reaches through a virtio console
// port, and the simulated MX Master 3S on it (tools/bluetooth/mouse.py), through the bluetooth
// service and the driver beneath it: the controller comes up, a scan hears the mouse, pairing from
// the bar item's pairing menu publishes its HID device, which HidPointer binds, and keeps its bond,
// the bar item lists it connected with its battery, which follows the mouse's notifications, the
// mouse's reports arrive, and once it sleeps and wakes it connects again under the same device.
// Then Bluetooth is turned off and on, and the service hands the controller the bond it kept, so
// the mouse connects again without pairing; `bt` lists it, and `bt forget` drops it. Then the
// simulated keyboard (tools/bluetooth/keyboard.py) pairs by passkey entry, which the person
// refusing cancels, and by numeric comparison, with the passkey read from the driver as the
// service's pairing sheet shows it; between them its Caps Lock lights its light and its mute key
// mutes the computer. Then the simulated phone (tools/bluetooth/phone.py) broadcasts
// service data, which `bluetooth.passkeys` gives for the hybrid transport's UUIDs alone. The
// simulated headphones (tools/bluetooth/headphones.py) are Classic: an inquiry finds them, they
// pair without a passkey, sound plays through them, `bt` disconnects and connects them, and they
// connect again by themselves, also with the bond the service kept. Runs where tools/run.py started
// them and named their control ports in btports=. See drivers/bluetooth.md.

namespace desktop::bluetooth_test {
namespace {
constexpr int kReadyAttempts = 100;
constexpr auto kReadyInterval = std::chrono::milliseconds(200);
constexpr uint32_t kScanMilliseconds = 4000;
constexpr const char *kMouseName = "MX Master 3S";
constexpr const char *kKeyboardName = "Test Keyboard";
constexpr const char *kHeadphonesName = "Test Headphones";

// How long the mouse may take to connect again once it wakes: its directed advertising against the
// driver's slow passive scan (drivers/bluetooth.md#reconnection).
constexpr int kReconnectAttempts = 150;

base::Async<bool> pause(base::Executor &executor) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::milliseconds(100));
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// Asks `done` every tenth of a second, `attempts` times at most, answering whether it held.
base::Async<bool> until(base::Executor &executor, int attempts,
                        std::function<base::Async<bool>()> done) {
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (co_await done()) {
      co_return true;
    }
    (void)co_await pause(executor);
  }
  co_return false;
}

// The device a class driver made of a peer's published HID device, in the class `kind`, polled
// until it binds, or empty: HidPointer's `pointer`, by default, or HidKeyboard's `keyboard`. The
// mouse has a vendor collection beside its mouse collection, so its mouse is published as a
// function under the peer's name.
base::Async<std::string> pointerOf(base::Executor &executor, const std::string &device,
                                   const char *kind = "pointer") {
  for (int attempt = 0; attempt < kReadyAttempts; ++attempt) {
    auto registryChannel = co_await base::openService(executor, "devices");
    if (registryChannel.ok()) {
      base::rpc::Client transport(executor, registryChannel.handles.service.take(),
                                  rpc::DeviceRegistry::kInterfaceId);
      rpc::DeviceRegistry::Client registry(transport);
      transport.start();
      auto request = registry.describeRequest();
      request.setClass(kind);
      auto described = co_await request.send();
      transport.stop();
      if (described.ok()) {
        for (auto bound : described.results().getDevices()) {
          std::string_view name = bound.getFirmwareName().cStr();
          if ((name == device) || name.starts_with(device + "/")) {
            co_return std::string(bound.getName().cStr());
          }
        }
      }
    }
    (void)co_await pause(executor);
  }
  co_return std::string();
}

// Stops `transport` once `limit` passes unless `done` is set first, which fails a call waiting on
// it, so a reply that never comes fails a check rather than the run.
base::Task watchdog(base::Executor &executor, std::shared_ptr<base::rpc::Client> transport,
                    std::shared_ptr<bool> done, std::chrono::milliseconds limit) {
  auto timer = base::Timer::create();
  timer.setAfter(limit);
  (void)co_await base::Awaitable(executor, timer.handle());
  if (!*done) {
    transport->stop();
  }
}

// A program opens the mouse's functions by their `hid` names (drivers/i2c.md#programs): its mouse
// collection's input and output are withheld, and its HID++ collection, which is not, answers the
// request the program sends with the report its class driver never sees.
base::Async<bool> programReaches(base::Executor &executor, const std::string &device,
                                 const std::function<void(const char *)> &fail) {
  auto service = co_await base::openService(executor, "devices");
  if (!service.ok()) {
    fail("the device registry would not open");
    co_return false;
  }
  base::rpc::Client registryTransport(executor, service.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();

  // Each function's `hid` name, by its collection.
  std::string mouseName;
  std::string vendorName;
  for (int attempt = 0; attempt < kReadyAttempts && (mouseName.empty() || vendorName.empty());
       ++attempt) {
    auto request = registry.describeRequest();
    request.setClass("hid");
    auto described = co_await request.send();
    if (described.ok()) {
      for (auto summary : described.results().getDevices()) {
        std::string_view firmwareName = summary.getFirmwareName().cStr();
        if (!firmwareName.starts_with(device + "/")) {
          continue;
        }
        for (auto identifier : summary.getIdentifiers()) {
          std::string_view text = identifier.cStr();
          if (text == "hid-collection:0001:0002") {
            mouseName = summary.getName().cStr();
          } else if (text == "hid-collection:ff43:0202") {
            vendorName = summary.getName().cStr();
          }
        }
      }
    }
    if (mouseName.empty() || vendorName.empty()) {
      (void)co_await pause(executor);
    }
  }
  if (mouseName.empty() || vendorName.empty()) {
    fail("the mouse's functions have no hid names");
    registryTransport.stop();
    co_return false;
  }

  auto openAs = [&](const std::string &name) -> base::Async<std::shared_ptr<base::rpc::Client>> {
    auto open = registry.openRequest();
    open.setName(name.c_str());
    auto opened = co_await open.send();
    if (!opened.ok()) {
      co_return nullptr;
    }
    auto transport = std::make_shared<base::rpc::Client>(executor, opened.handles.device.take(),
                                                         rpc::HidDevice::kInterfaceId);
    transport->start();
    co_return transport;
  };

  auto ok = true;
  auto mouseTransport = co_await openAs(mouseName);
  if (!mouseTransport) {
    fail("the mouse's function would not open as a program");
    ok = false;
  } else {
    rpc::HidDevice::Client mouse(*mouseTransport);
    auto about = co_await mouse.describeRequest().send();
    if (!about.ok() || !about.results().getWithheld() ||
        (about.results().getBus() != ::HidBus::BLUETOOTH) ||
        (std::string_view(about.results().getDevice().cStr()) != device) ||
        (std::string_view(about.results().getName().cStr()) != kMouseName) ||
        (about.results().getCollections().size() != 1) ||
        (about.results().getCollections()[0] != 0)) {
      fail("the mouse's function did not describe itself as withheld, on Bluetooth, as the mouse");
      ok = false;
    }
    auto read = mouse.readRequest();
    read.setCount(1);
    auto output = mouse.setOutputRequest();
    output.setReportId(2);
    output.initReport(7);
    if (((co_await read.send()).status() != SystemCallError::kAccessDenied) ||
        ((co_await output.send()).status() != SystemCallError::kAccessDenied)) {
      fail("a program reached the mouse's withheld input or output");
      ok = false;
    }
    mouseTransport->stop();
  }

  auto vendorTransport = co_await openAs(vendorName);
  if (!vendorTransport) {
    fail("the mouse's HID++ function would not open as a program");
    registryTransport.stop();
    co_return false;
  }
  rpc::HidDevice::Client vendor(*vendorTransport);
  auto about = co_await vendor.describeRequest().send();
  if (!about.ok() || about.results().getWithheld() ||
      (about.results().getCollections().size() != 1) ||
      (about.results().getCollections()[0] != 1)) {
    fail("the mouse's HID++ function did not describe itself as the second collection, readable");
    ok = false;
  }

  // HID++ 2.0's root feature, GetProtocolVersion with software ID 0xa and ping byte 0x5a, to the
  // device index a Bluetooth device answers to.
  std::vector<uint8_t> request(19, 0);
  request[0] = 0xff;
  request[2] = 0x1a;
  request[5] = 0x5a;
  auto send = vendor.setOutputRequest();
  send.setReportId(0x11);
  send.setReport(capnp::Data::Reader(request.data(), request.size()));
  auto done = std::make_shared<bool>(false);
  executor.spawn(watchdog(executor, vendorTransport, done, std::chrono::seconds(10)));
  if (!(co_await send.send()).ok()) {
    fail("the HID++ request was not sent");
    ok = false;
  } else {
    auto read = vendor.readRequest();
    read.setCount(1);
    auto answer = co_await read.send();
    std::vector<uint8_t> expected = {0x11, 0xff, 0x00, 0x1a, 4, 5, 0x5a};
    expected.resize(20, 0);
    if (!answer.ok() || (answer.results().getReports().size() != 1)) {
      fail("the HID++ answer was not read");
      ok = false;
    } else {
      auto data = answer.results().getReports()[0].getData();
      if (std::vector<uint8_t>(data.begin(), data.end()) != expected) {
        fail("the HID++ answer read was not the mouse's");
        ok = false;
      }
    }
  }
  *done = true;
  vendorTransport->stop();
  registryTransport.stop();
  if (ok) {
    printf("  A program read the mouse's HID++ answer through %s; %s's input was withheld.\n",
           vendorName.c_str(), mouseName.c_str());
  }
  co_return ok;
}

// Runs the bt command, answering its exit status, or -1 if it did not run, and what it printed.
std::pair<int, std::string> bt(std::vector<std::string> words) {
  int ends[2];
  if (pipe(ends)) {
    return {-1, {}};
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 2);
  std::vector<char *> arguments{const_cast<char *>("bt")};
  for (auto &word : words) {
    arguments.push_back(word.data());
  }
  arguments.push_back(nullptr);
  char *environment[] = {const_cast<char *>("PATH=/Desktop/Tools:/Desktop/Apps"), nullptr};
  pid_t child = -1;
  auto error = posix_spawnp(&child, "bt", &actions, nullptr, arguments.data(), environment);
  posix_spawn_file_actions_destroy(&actions);
  close(ends[1]);

  std::string output;
  int code = -1;
  if (!error) {
    char buffer[256];
    ssize_t got;
    while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
      output.append(buffer, static_cast<size_t>(got));
    }
    int status = 0;
    if ((waitpid(child, &status, 0) == child) && WIFEXITED(status)) {
      code = WEXITSTATUS(status);
    }
  }
  close(ends[0]);
  return {code, output};
}

std::string addressText(const std::vector<uint8_t> &bytes) {
  std::string written;
  char digits[4];
  for (size_t i = 0; i < bytes.size(); ++i) {
    snprintf(digits, sizeof(digits), i ? ":%02x" : "%02x", bytes[i]);
    written += digits;
  }
  return written;
}

// The mouse as the bluetooth service lists it, with whether Bluetooth is off and the controller up.
struct Listed {
  bool found = false;
  std::vector<uint8_t> address;
  ::BluetoothAddressType type = ::BluetoothAddressType::PUBLIC;
  std::string controller;
  bool connected = false;
  std::string device;
  int battery = -1;
  bool off = false;
  bool up = false;
};

base::Async<Listed> listed(rpc::BluetoothDevices::Client &bluetooth, const std::string &name,
                           std::string_view wanted = kMouseName) {
  Listed result;
  auto status = co_await bluetooth.statusRequest().send();
  if (status.ok()) {
    result.off = status.results().getOff();
    for (auto found : status.results().getControllers()) {
      result.up =
          result.up || ((std::string_view(found.getName().cStr()) == name) && found.getUp());
    }
    for (auto device : status.results().getDevices()) {
      if (std::string_view(device.getName().cStr()) == wanted) {
        auto bytes = device.getAddress().getBytes();
        result.found = true;
        result.address.assign(bytes.begin(), bytes.end());
        result.type = device.getAddress().getType();
        result.controller = device.getController().cStr();
        result.connected = device.getConnected();
        result.device = device.getDevice().cStr();
        result.battery = device.getBattery();
      }
    }
  }
  co_return result;
}

// An entry the bar item's menu `menu` shows now, by its label: its identifier, empty when the menu
// has no such entry, whether it is enabled, and its detail.
struct BarEntry {
  std::string identifier;
  bool enabled = false;
  std::string detail;
};

base::Async<BarEntry> barEntry(rpc::BarItem::Client &item, std::string_view menu,
                               std::string_view label) {
  BarEntry found;
  auto request = item.stateRequest();
  request.setSince(0);
  auto answered = co_await request.send();
  if (!answered.ok() || !answered.results().getState().getPopup().isMenus()) {
    co_return found;
  }
  for (auto shown : answered.results().getState().getPopup().getMenus()) {
    if (std::string_view(shown.getIdentifier().cStr()) != menu) {
      continue;
    }
    for (auto entry : shown.getEntries()) {
      if (!entry.isSeparator() && (std::string_view(entry.getLabel().cStr()) == label)) {
        found = {entry.getIdentifier().cStr(), entry.getEnabled(), entry.getDetail().cStr()};
      }
    }
  }
  co_return found;
}

// Input reports the driver has received from the mouse, or another peer.
base::Async<uint64_t> reports(rpc::Bluetooth::Client &controller,
                              std::string_view peer = kMouseName) {
  uint64_t count = 0;
  auto devices = co_await controller.devicesRequest().send();
  if (devices.ok()) {
    for (auto device : devices.results().getDevices()) {
      if (std::string_view(device.getName().cStr()) == peer) {
        count = device.getReports();
      }
    }
  }
  co_return count;
}

// A pairing through the service, which runs while the steps answering its prompt do.
struct Pairing {
  bool done = false;
  SystemCallError status = SystemCallError::kSuccess;
};

base::Task pairThrough(rpc::BluetoothDevices::Client &bluetooth, std::string controller,
                       std::vector<uint8_t> address, ::BluetoothAddressType type,
                       std::shared_ptr<Pairing> pairing) {
  auto request = bluetooth.pairRequest();
  request.setController(controller.c_str());
  auto into = request.initAddress();
  into.setBytes(capnp::Data::Reader(address.data(), address.size()));
  into.setType(type);
  auto answered = co_await request.send();
  pairing->status = answered.status();
  pairing->done = true;
}

// The passkey the driver shows for a pairing with `address`, and whether it is compared, once it
// asks for the person.
struct Asked {
  uint32_t passkey = 0;
  bool compare = false;
};

base::Async<std::optional<Asked>> promptFor(base::Executor &executor,
                                            rpc::Bluetooth::Client &controller,
                                            const std::vector<uint8_t> &address) {
  std::optional<Asked> found;
  (void)co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
    auto answered = co_await controller.promptsRequest().send();
    if (answered.ok()) {
      for (auto prompt : answered.results().getPrompts()) {
        auto bytes = prompt.getAddress().getBytes();
        if (std::vector<uint8_t>(bytes.begin(), bytes.end()) == address) {
          found = Asked{prompt.getPasskey(), prompt.getCompare()};
        }
      }
    }
    co_return found.has_value();
  });
  co_return found;
}

// The keyboard pairs by passkey: refused, typed, and compared. A keyboard must pair by a passkey,
// so its bond is authenticated.
base::Async<bool> pairKeyboard(base::Executor &executor, rpc::Bluetooth::Client &controller,
                               rpc::BluetoothDevices::Client &bluetooth, const std::string &name,
                               const std::function<void(const char *)> &fail) {
  auto port = *controlPort(Simulated::kKeyboard);
  Peripheral keys(port);
  if (!keys.valid()) {
    fail("the keyboard's control port would not connect");
    co_return false;
  }
  if (auto stale = co_await listed(bluetooth, name, kKeyboardName); stale.found) {
    auto forget = bluetooth.forgetRequest();
    auto address = forget.initAddress();
    address.setBytes(capnp::Data::Reader(stale.address.data(), stale.address.size()));
    address.setType(stale.type);
    (void)co_await forget.send();
  }

  // Each pairing that fails drops the peer, so each is heard afresh first.
  std::vector<uint8_t> address;
  auto type = ::BluetoothAddressType::PUBLIC;
  auto hear = [&]() -> base::Async<bool> {
    auto scan = bluetooth.scanRequest();
    scan.setController(name.c_str());
    scan.setMilliseconds(kScanMilliseconds / 2);
    auto scanned = co_await scan.send();
    if (scanned.ok()) {
      for (auto peer : scanned.results().getPeers()) {
        if ((std::string_view(peer.getName().cStr()) == kKeyboardName) &&
            (peer.getAppearance() == 0x03c1)) {
          auto bytes = peer.getAddress().getBytes();
          address.assign(bytes.begin(), bytes.end());
          type = peer.getAddress().getType();
          co_return true;
        }
      }
    }
    co_return false;
  };
  // Whether the controller holds a bond for the keyboard, and its long-term key is authenticated.
  auto bond = [&]() -> base::Async<std::pair<bool, bool>> {
    auto bonds = co_await controller.bondsRequest().send();
    if (bonds.ok()) {
      for (auto held : bonds.results().getBonds()) {
        auto bytes = held.getAddress().getBytes();
        if (std::vector<uint8_t>(bytes.begin(), bytes.end()) == address) {
          co_return std::pair{true, held.hasPeerLongTermKey() &&
                                        held.getPeerLongTermKey().getAuthenticated() &&
                                        held.getPeerLongTermKey().getSecureConnections()};
        }
      }
    }
    co_return std::pair{false, false};
  };
  auto start = [&]() {
    auto pairing = std::make_shared<Pairing>();
    executor.spawn(pairThrough(bluetooth, name, address, type, pairing));
    return pairing;
  };
  auto finished = [&](std::shared_ptr<Pairing> pairing) -> base::Async<bool> {
    co_return co_await until(executor, kReconnectAttempts,
                             [pairing]() -> base::Async<bool> { co_return pairing->done; });
  };
  auto answer = [&](bool accept) -> base::Async<bool> {
    auto request = controller.answerRequest();
    auto into = request.initAddress();
    into.setBytes(capnp::Data::Reader(address.data(), address.size()));
    into.setType(type);
    request.setAccept(accept);
    co_return (co_await request.send()).ok();
  };

  // Refused: the person cancels the passkey, which fails the pairing and keeps nothing.
  if (!(co_await hear())) {
    fail("a scan did not hear the keyboard as a keyboard");
    co_return false;
  }
  auto refused = start();
  auto asked = co_await promptFor(executor, controller, address);
  if (!asked || asked->compare) {
    fail("the driver gave no passkey to type on the keyboard");
    co_return false;
  }
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        co_return keys.ask("asked").starts_with("ok passkey=1");
      }))) {
    fail("the keyboard was not asked for a passkey");
  }
  if (!(co_await answer(false))) {
    fail("the driver would not take the person's refusal");
  }
  if (!(co_await finished(refused)) || (refused->status != SystemCallError::kCanceled)) {
    base::logError("Refusing the keyboard's pairing gave %ld.", static_cast<long>(refused->status));
    fail("refusing the keyboard's passkey did not cancel the pairing");
  }
  if ((co_await bond()).first || (co_await listed(bluetooth, name, kKeyboardName)).found) {
    fail("a refused pairing with the keyboard kept a bond");
  }

  // Typed: the passkey the driver shows, typed on the keyboard, pairs it, authenticated.
  if (!(co_await hear())) {
    fail("a scan did not hear the keyboard after the refused pairing");
    co_return false;
  }
  auto typed = start();
  asked = co_await promptFor(executor, controller, address);
  if (!asked || asked->compare) {
    fail("the driver gave no passkey to type on the keyboard");
    co_return false;
  }
  char typing[16];
  snprintf(typing, sizeof(typing), "type %06u", asked->passkey);
  if (!(co_await until(executor, kReadyAttempts,
                       [&]() -> base::Async<bool> { co_return keys.ask(typing) == "ok"; }))) {
    fail("the keyboard would not take the passkey");
  }
  if (!(co_await finished(typed)) || (typed->status != SystemCallError::kSuccess)) {
    base::logError("Pairing with the keyboard gave %ld.", static_cast<long>(typed->status));
    fail("the keyboard did not pair by the passkey typed on it");
    co_return false;
  }
  if (!(co_await bond()).second) {
    fail("the keyboard's bond is not an authenticated LE Secure Connections bond");
  }
  auto keyboard = co_await listed(bluetooth, name, kKeyboardName);
  if (!keyboard.found || !keyboard.connected || keyboard.device.empty()) {
    fail("the service does not list the paired keyboard connected, with its device");
  } else if ((co_await pointerOf(executor, keyboard.device, "keyboard")).empty()) {
    fail("no keyboard driver bound the keyboard's HID device");
  }
  if (auto state = keys.ask("state");
      state != "ok connected=1 encrypted=1 authenticated=1 subscribed=1 bonded=1") {
    base::logError("The keyboard says: %s", state.c_str());
    fail("the keyboard is not connected, authenticated, subscribed and bonded");
  }
  // A report with no keys down, which types nothing.
  auto before = co_await reports(controller, kKeyboardName);
  if ((keys.ask("report 0 0") != "ok") ||
      !(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        co_return (co_await reports(controller, kKeyboardName)) > before;
      }))) {
    fail("the keyboard's report did not arrive");
  }
  printf("  Paired with the keyboard by a passkey typed on it, as %s; refused, it did not pair.\n",
         keyboard.device.c_str());

  // Caps Lock pressed on it lights its light, through the compositor, HidKeyboard and its output
  // report; the light comes back when the keyboard reconnects with it out; pressed again, it goes
  // out. The second press leaves the seat's Caps Lock as it was for the rest of the suite.
  auto lit = [&](const char *want) -> base::Async<bool> {
    co_return co_await until(executor, kReconnectAttempts,
                             [&]() -> base::Async<bool> { co_return keys.ask("lights") == want; });
  };
  auto capsLock = [&]() {
    return (keys.ask("report 0 0x39") == "ok") && (keys.ask("report 0 0") == "ok");
  };
  if (!capsLock() || !(co_await lit("ok lights=2"))) {
    fail("Caps Lock pressed on the keyboard did not light its light");
  } else {
    if ((keys.ask("disconnect") != "ok") || !(co_await lit("ok lights=0")) ||
        !(co_await until(executor, kReconnectAttempts, [&]() -> base::Async<bool> {
          co_return (co_await listed(bluetooth, name, kKeyboardName)).connected;
        }))) {
      fail("the keyboard did not disconnect and connect again");
    } else if (!(co_await lit("ok lights=2"))) {
      fail("the keyboard's Caps Lock light was not lit again when it reconnected");
    }
    if (!capsLock() || !(co_await lit("ok lights=0"))) {
      fail("Caps Lock pressed again did not put the keyboard's light out");
    } else {
      printf("  Caps Lock lit the keyboard's light, again after it reconnected, and put it out.\n");
    }
  }

  // The mute key, a consumer control, mutes the computer through HidKeyboard, the compositor and
  // the audio service; pressed again, it leaves the sound as it was.
  auto audioOpened = co_await base::openService(executor, "audio");
  if (!audioOpened.ok()) {
    fail("the audio service did not open");
  } else {
    base::rpc::Client audioTransport(executor, audioOpened.handles.service.take(),
                                     rpc::Audio::kInterfaceId);
    rpc::Audio::Client audio(audioTransport);
    audioTransport.start();
    auto muted = [&]() -> base::Async<bool> {
      auto state = co_await audio.masterVolumeRequest().send();
      co_return state.ok() && state.results().getMuted();
    };
    auto was = co_await muted();
    for (auto want : {!was, was}) {
      if ((keys.ask("control 0xe2") != "ok") || (keys.ask("control 0") != "ok") ||
          !(co_await until(executor, kReadyAttempts,
                           [&]() -> base::Async<bool> { co_return (co_await muted()) == want; }))) {
        fail("the keyboard's mute key did not change the sound");
        break;
      }
      if (want == was) {
        printf("  The keyboard's mute key muted the computer, and put the sound back.\n");
      }
    }
    audioTransport.close();
  }

  // The transport keys reach what started playing last, and what played before it once that has
  // gone. The first press of each may come before the compositor has heard what plays.
  {
    std::vector<window::MediaKey> before, after;
    window::MediaSession earlier(executor, [&](window::MediaKey key) { before.push_back(key); });
    window::MediaSession later(executor, [&](window::MediaKey key) { after.push_back(key); });
    auto press = [&](const char *usage) {
      return (keys.ask(std::string("control ") + usage) == "ok") && (keys.ask("control 0") == "ok");
    };
    // Presses Play/Pause until `heard` has a key.
    auto reaches = [&](std::vector<window::MediaKey> &heard) -> base::Async<bool> {
      heard.clear();
      co_return co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        if (heard.empty()) {
          (void)press("0xcd");
        }
        co_return !heard.empty();
      });
    };
    earlier.report(window::MediaPlayback::kPlaying);
    auto first = co_await reaches(before);
    later.report(window::MediaPlayback::kPlaying);
    auto second = first && co_await reaches(after);
    after.clear();
    before.clear();
    auto each = second && press("0xb5") && press("0xb6") && press("0xb7") &&
                co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
                  co_return std::ranges::search(after, std::array{window::MediaKey::kNext,
                                                                  window::MediaKey::kPrevious,
                                                                  window::MediaKey::kStop})
                          .size() == 3;
                });
    auto only = each && before.empty();
    later.stop();
    if (!only || !(co_await reaches(before))) {
      fail("the keyboard's media keys did not reach what plays");
    } else {
      printf("  The keyboard's media keys reached what started playing last.\n");
    }
    earlier.stop();
  }

  // Compared: a keyboard with a display shows the same number, and the person confirms it.
  auto forgetKeyboard = [&]() -> base::Async<bool> {
    auto forget = bluetooth.forgetRequest();
    auto into = forget.initAddress();
    into.setBytes(capnp::Data::Reader(address.data(), address.size()));
    into.setType(type);
    auto forgot = (co_await forget.send()).ok();
    auto said = keys.ask("forget");
    if (said != "ok") {
      base::logError("The keyboard, told to forget, says: %s", said.c_str());
    }
    co_return (said == "ok") && forgot;
  };
  if (!(co_await forgetKeyboard()) || (keys.ask("display 1") != "ok") || !(co_await hear())) {
    fail("the keyboard could not be forgotten and heard again");
    co_return false;
  }
  auto compared = start();
  asked = co_await promptFor(executor, controller, address);
  if (!asked || !asked->compare) {
    fail("the driver gave no passkey to compare with the keyboard's");
    co_return false;
  }
  auto shown = std::to_string(asked->passkey);
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        co_return keys.ask("asked").ends_with(" compared=" + shown);
      }))) {
    fail("the keyboard did not show the passkey the driver did");
  }
  if (!(co_await answer(true))) {
    fail("the driver would not take the person's confirmation");
  }
  if (!(co_await finished(compared)) || (compared->status != SystemCallError::kSuccess)) {
    base::logError("Comparing with the keyboard gave %ld.", static_cast<long>(compared->status));
    fail("the keyboard did not pair by comparison");
  } else if (!(co_await bond()).second) {
    fail("the compared keyboard's bond is not an authenticated LE Secure Connections bond");
  } else {
    printf("  Paired with the keyboard by comparing passkeys.\n");
  }

  (void)co_await forgetKeyboard();
  (void)keys.ask("display 0");
  co_return true;
}

// What `bluetooth.passkeys` gives as an advertisement.
struct Advertised {
  uint16_t uuid = 0;
  std::string data;
};

std::string hex(capnp::Data::Reader data) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string written;
  for (auto byte : data) {
    written += kDigits[byte >> 4];
    written += kDigits[byte & 15];
  }
  return written;
}

// Asks `bluetooth.passkeys` for advertisements until one for `uuid` carries `data`, for 20 s at
// most, answering whether it came, and noting in `others` any UUID but the hybrid transport's.
base::Async<bool> hearAdvertised(rpc::BluetoothPasskeys::Client &passkeys, uint16_t uuid,
                                 const std::string &data, bool &others) {
  uint64_t since = 0;
  for (int attempt = 0; attempt < 10; ++attempt) {
    auto request = passkeys.advertisementsRequest();
    request.setSince(since);
    request.setMilliseconds(2000);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return false;
    }
    since = answered.results().getGeneration();
    for (auto advertisement : answered.results().getAdvertisements()) {
      auto heard = advertisement.getUuid();
      if ((heard != 0xfff9) && (heard != 0xfde2)) {
        others = true;
      }
      if ((heard == uuid) && (hex(advertisement.getData()) == data)) {
        co_return true;
      }
    }
  }
  co_return false;
}

// The simulated phone broadcasts what a phone offering a passkey does, with service data for
// another UUID beside it: `bluetooth.passkeys` says Bluetooth is on and gives the hybrid
// transport's data alone, under FIDO's UUID and then Google's, and once nothing has asked for a
// while the driver's scan has ended and forgotten it (drivers/bluetooth.md#passkeys-from-a-phone).
base::Async<bool> hearPhone(base::Executor &executor, rpc::Bluetooth::Client &controller,
                            const std::function<void(const char *)> &fail) {
  auto port = *controlPort(Simulated::kPhone);
  Peripheral phone(port);
  if (!phone.valid()) {
    fail("the simulated phone's control port would not connect");
    co_return false;
  }
  auto opened = co_await base::openService(executor, "bluetooth.passkeys");
  if (!opened.ok()) {
    fail("bluetooth.passkeys would not open");
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::BluetoothPasskeys::kInterfaceId);
  rpc::BluetoothPasskeys::Client passkeys(transport);
  transport.start();

  auto state = co_await passkeys.stateRequest().send();
  if (!state.ok() || !state.results().getPresent() || !state.results().getOn()) {
    fail("bluetooth.passkeys did not say Bluetooth is on");
  }

  // Twenty bytes, as a hybrid advertisement carries, and the Eddystone UUID's data beside them.
  const std::string fido = "00112233445566778899aabbccddeeff01234567";
  const std::string google = "ffeeddccbbaa99887766554433221100fedcba98";
  bool others = false;
  if (phone.ask("advertise fff9 " + fido + " feaa 10e7") != "ok") {
    fail("the simulated phone would not advertise");
  } else if (!co_await hearAdvertised(passkeys, 0xfff9, fido, others)) {
    fail("bluetooth.passkeys did not give the phone's advertisement under FIDO's UUID");
  } else if (phone.ask("advertise fde2 " + google) != "ok") {
    fail("the simulated phone would not advertise again");
  } else if (!co_await hearAdvertised(passkeys, 0xfde2, google, others)) {
    fail("bluetooth.passkeys did not give the phone's changed advertisement under Google's UUID");
  } else {
    printf(
        "  bluetooth.passkeys heard the phone's advertisements, under FIDO's UUID and Google's.\n");
  }
  if (others) {
    fail("bluetooth.passkeys gave service data for a UUID but the hybrid transport's");
  }
  (void)phone.ask("quiet");
  transport.stop();

  // Asked for nothing, as the call is refused; then, past the five seconds the scan outlasts its
  // last caller, a scan started afresh holds nothing of the phone's.
  auto none = co_await controller.serviceDataRequest().send();
  if (none.ok() || (none.status() != SystemCallError::kInvalid)) {
    fail("the driver did not refuse a call for service data naming no UUIDs");
  }
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::seconds(7));
  (void)co_await base::Awaitable(executor, timer.handle());
  auto request = controller.serviceDataRequest();
  auto uuids = request.initUuids(2);
  uuids.set(0, 0xfff9);
  uuids.set(1, 0xfde2);
  auto fresh = co_await request.send();
  if (!fresh.ok() || fresh.results().getHeard().size()) {
    fail("the driver's scan for service data did not end and forget what it heard");
  }
  co_return true;
}

// What the headphones say of their stream: its state and codec, then what they heard since they
// last counted from zero, in samples and those of frames with sound in them, packets and frames.
struct Heard {
  std::string state, codec;
  unsigned samples = 0, sounding = 0, missing = 0, wrong = 0;
};

Heard heardBy(Peripheral &headphones) {
  Heard heard;
  char state[16] = {}, codec[16] = {};
  auto said = headphones.ask("stream");
  if (sscanf(said.c_str(), "ok %15s %15s samples=%u sounding=%u missing=%u wrong=%u", state, codec,
             &heard.samples, &heard.sounding, &heard.missing, &heard.wrong) == 6) {
    heard.state = state;
    heard.codec = codec;
  }
  return heard;
}

// What the headphones say of their volume and of what they were told plays.
struct Told {
  unsigned volume = 0;
  std::string playing;
};
Told toldTo(Peripheral &headphones) {
  Told told;
  char playing[16] = {};
  auto said = headphones.ask("remote");
  if (sscanf(said.c_str(), "ok volume=%u playing=%15s", &told.volume, playing) == 2) {
    told.playing = playing;
  }
  return told;
}

// What the headphones say of their hands-free service: the codec of the voice link, or none;
// whether the service is connected and a call is on; the volume they keep for calls; and of the
// last link, the milliseconds of sound that came and of those with sound in them, how often sound
// broke off and how often the link stalled, the frames missing, and the bytes that were in none.
struct Called {
  std::string codec;
  unsigned ready = 0, calling = 0, volume = 0, came = 0, sounding = 0, breaks = 0, stalls = 0,
           missing = 0, stray = 0;
};
Called calledBy(Peripheral &headphones) {
  Called called;
  char codec[16] = {};
  auto said = headphones.ask("voice");
  if (sscanf(said.c_str(),
             "ok %15s ready=%u calling=%u volume=%u ms=%u sounding=%u breaks=%u stalls=%u "
             "missing=%u stray=%u",
             codec, &called.ready, &called.calling, &called.volume, &called.came, &called.sounding,
             &called.breaks, &called.stalls, &called.missing, &called.stray) >= 4) {
    called.codec = codec;
  }
  return called;
}

// How loud a 400 Hz tone is in samples at 16 kHz.
double toneIn(const std::vector<int16_t> &samples) {
  double along = 0, across = 0;
  for (size_t at = 0; at < samples.size(); ++at) {
    auto turn = 2 * M_PI * 400 * static_cast<double>(at) / 16000;
    along += samples[at] * std::cos(turn);
    across += samples[at] * std::sin(turn);
  }
  return 2 * std::hypot(along, across) / static_cast<double>(std::max<size_t>(samples.size(), 1));
}

// Records a second from the connected headphones' microphone through the microphone service, over
// a voice link in `codec`, and has the tone they hear. `during` runs while it still records, and
// what it answers is passed on; the headphones are back out of the call after.
base::Async<bool> recordFromHeadphones(base::Executor &executor, Peripheral &headphones,
                                       const char *codec,
                                       const std::function<void(const char *)> &fail,
                                       std::function<base::Async<bool>()> during) {
  auto rests = [&]() -> base::Async<bool> {
    auto called = calledBy(headphones);
    co_return called.ready && !called.calling && (called.codec == "none");
  };
  if (!(co_await until(executor, kReconnectAttempts, rests))) {
    base::logError("The headphones say: %s", headphones.ask("voice").c_str());
    fail("the headphones' hands-free service was not connected, with no call on");
    co_return false;
  }

  microphone::Recording recording(executor);
  if (auto status = co_await recording.open(); status != SystemCallError::kSuccess) {
    base::logError("The microphone service gave %ld.", static_cast<long>(status));
    fail("the microphone service did not open");
    co_return false;
  }
  std::string identity;
  if (!(co_await until(executor, 50, [&]() -> base::Async<bool> {
        uint32_t generation = 0;
        std::vector<microphone::Microphone> listed;
        std::string chosen;
        (void)co_await recording.list(generation, listed, chosen);
        for (const auto &each : listed) {
          if (each.identity.starts_with("bluetooth:") && (each.name == kHeadphonesName)) {
            identity = each.identity;
          }
        }
        // It is used by default only where there is no other.
        co_return !identity.empty() && ((listed.size() == 1) == (chosen == identity));
      }))) {
    fail("the headphones' microphone is not listed, or was put before another");
    co_return false;
  }

  microphone::Format format{16000, 1, 320};
  if (auto status = co_await recording.start(identity, format);
      status != SystemCallError::kSuccess) {
    base::logError("Recording gave %ld. The headphones say: %s", static_cast<long>(status),
                   headphones.ask("voice").c_str());
    fail("the headphones' microphone did not record");
    co_return false;
  }
  // A fifth of a second in which it begins, then a second.
  std::vector<int16_t> heard;
  for (unsigned period = 0; period < 60; ++period) {
    microphone::Sound sound;
    if (auto status = co_await recording.next(sound); status != SystemCallError::kSuccess) {
      base::logError("A period gave %ld.", static_cast<long>(status));
      break;
    }
    if (period >= 10) {
      heard.insert(heard.end(), sound.samples.begin(), sound.samples.end());
    }
  }
  auto called = calledBy(headphones);
  auto good = true;
  if (auto loud = toneIn(heard); (heard.size() != 16000) || (loud < 7000) || (loud > 9000)) {
    base::logError("Of %zu samples the tone is %.0f loud. The headphones say: %s", heard.size(),
                   loud, headphones.ask("voice").c_str());
    fail("what the headphones hear was not recorded");
    good = false;
  } else if ((called.codec != codec) || !called.calling || (heardBy(headphones).state != "open")) {
    base::logError("The headphones say: %s, %s", headphones.ask("voice").c_str(),
                   headphones.ask("stream").c_str());
    fail("the headphones were not in a call, their music suspended, while they recorded");
    good = false;
  } else {
    printf("  Recorded what the headphones hear, over %s.\n", codec);
  }
  if (during) {
    good = (co_await during()) && good;
  }
  (void)co_await recording.stop();
  if (!(co_await until(executor, 50, rests))) {
    base::logError("The headphones say: %s", headphones.ask("voice").c_str());
    fail("the headphones' call did not end with the recording");
    good = false;
  }
  co_return good;
}

// How many times the volume on the bar was announced, or nothing if it cannot be read.
base::Async<std::optional<uint32_t>> volumeAnnounced(base::Executor &executor) {
  auto opened = co_await base::openService(executor, "bar.volume");
  if (!opened.ok()) {
    co_return std::nullopt;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(transport);
  transport.start();
  std::optional<uint32_t> announced;
  if (auto told = co_await item.stateRequest().send(); told.ok()) {
    announced = told.results().getState().getAnnounced();
  }
  transport.close();
  co_return announced;
}

// The master volume, or a negative number.
base::Async<double> masterVolume(rpc::Audio::Client &audio) {
  auto told = co_await audio.masterVolumeRequest().send();
  co_return told.ok() ? told.results().getPercent() : -1;
}

// Sound through the connected headphones, by the audio service: it plays there from when they
// connect, as AAC they can read with nothing missing; headphones switched off pause what plays; and
// it plays there again once they are back, as SBC, over a stream they set up themselves. What rests
// longer than the driver waits is suspended. Meanwhile the master volume is the one the headphones
// keep, changed on either side and announced on the bar when it is changed on theirs, and
// `speakers`, what it was before them, again when they are gone; and their buttons control what
// plays.
base::Async<bool> playToHeadphones(base::Executor &executor, Peripheral &headphones,
                                   double speakers, const std::function<void(const char *)> &fail) {
  auto opened = co_await base::openService(executor, "audio");
  if (!opened.ok()) {
    fail("the audio service did not open");
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  auto through = [&](bool wanted) -> base::Async<bool> {
    co_return co_await until(executor, kReconnectAttempts, [&]() -> base::Async<bool> {
      auto outputs = co_await audio.outputsRequest().send();
      co_return outputs.ok() &&
          (std::string_view(outputs.results().getPlaying().cStr()).starts_with("bluetooth:") ==
           wanted);
    });
  };
  if (!(co_await through(true))) {
    base::logError("The headphones say: %s", headphones.ask("stream").c_str());
    fail("sound did not move to the headphones when they connected");
    transport.close();
    co_return false;
  }

  auto before = co_await audio.masterVolumeRequest().send();
  auto setVolume = [&](double percent) -> base::Async<bool> {
    auto request = audio.setMasterVolumeRequest();
    request.setPercent(percent);
    co_return (co_await request.send()).ok();
  };
  auto follows = [&](double percent) -> base::Async<bool> {
    co_return co_await until(executor, 50, [&, percent]() -> base::Async<bool> {
      co_return std::abs((co_await masterVolume(audio)) - percent) < 0.5;
    });
  };
  // They are switched on at 50 of 127.
  if (!(co_await follows(100.0 * 50 / 127))) {
    base::logError("The master volume is %.1f%%.", co_await masterVolume(audio));
    fail("the master volume is not the one the headphones keep");
  }
  auto quiet = co_await volumeAnnounced(executor);
  (void)co_await setVolume(100);

  // Plays a square wave for `buffers` buffers, keeping as many ahead as the service takes, and
  // answers whether all of it was taken. `latency` is the least it was told of, and `played` how
  // many frames that was.
  auto latency = std::make_shared<uint32_t>(0);
  auto played = std::make_shared<uint32_t>(0);
  auto play = [&](unsigned buffers) -> base::Async<bool> {
    auto configure = audio.configureRequest();
    configure.setSampleRate(48000);
    configure.setChannels(2);
    auto configured = co_await configure.send();
    if (!configured.ok()) {
      base::logError("A stream to the headphones was refused with %ld.",
                     static_cast<long>(configured.status()));
      co_return false;
    }
    base::Pageset pages = configured.handles.pages.take();
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, pages.size());
    auto *pcm = reinterpret_cast<uint8_t *>(
        mapping.map(pages, pages.size(), MemoryPermissions::kReadWrite));
    auto frames = configured.results().getMaxFrames();
    *played = buffers * frames;
    *latency = configured.results().getLatency();
    std::deque<rpc::Audio::SubmitSend> sent;
    bool taken = true;
    auto finished = [&]() -> base::Async<bool> {
      auto reply = co_await sent.front();
      sent.pop_front();
      if (reply.ok()) {
        *latency = std::min(*latency, reply.results().getLatency());
      }
      co_return reply.ok();
    };
    for (unsigned index = 0; taken && (index < buffers); ++index) {
      if (sent.size() == configured.results().getQueueBuffers()) {
        taken = co_await finished();
      }
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        taken = false;
        break;
      }
      auto *samples = reinterpret_cast<int16_t *>(pcm + acquired.results().getOffset());
      for (uint32_t frame = 0; frame < frames; ++frame) {
        samples[frame * 2] = samples[frame * 2 + 1] = (frame / 64) % 2 ? 4000 : -4000;
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames);
      sent.push_back(submit.send());
    }
    while (!sent.empty()) {
      taken = (co_await finished()) && taken;
    }
    taken = (co_await audio.drainRequest().send()).ok() && taken;
    taken = (co_await audio.stopRequest().send()).ok() && taken;
    co_return taken;
  };

  // Two seconds, of which the end reaches the headphones too.
  static constexpr unsigned kBuffers = 94;
  auto heard = [&](const char *codec, const char *what) -> base::Async<bool> {
    if (headphones.ask("listen") != "ok") {
      fail("the headphones do not count what they hear");
      co_return false;
    }
    auto taken = co_await play(kBuffers);
    auto good = co_await until(executor, 10, [&]() -> base::Async<bool> {
      auto counted = heardBy(headphones);
      co_return (counted.sounding >= *played) && (counted.codec == codec) && !counted.missing &&
          !counted.wrong;
    });
    auto counted = heardBy(headphones);
    if (!taken || !good) {
      base::logError("Of %u frames, the headphones say: %s", *played,
                     headphones.ask("stream").c_str());
      fail(what);
      co_return false;
    }
    // They say they take 180 ms to play what reaches them.
    if ((*latency < 180'000) || (*latency > 600'000)) {
      base::logError("The least latency was %u us.", *latency);
      fail("what plays through the headphones is not told how late it is heard");
      co_return false;
    }
    printf("  The headphones heard all %u samples as %s, none missing, at least %u ms late.\n",
           *played, codec, *latency / 1000);
    co_return true;
  };
  auto good = co_await heard("aac", "what played did not reach the headphones whole");

  // Recorded from while it plays: that goes over the voice link meanwhile, in the call's volume,
  // and over the stream again after.
  {
    (void)headphones.ask("listen");
    auto taken = std::make_shared<int>(-1);
    executor.spawn([](auto play, std::shared_ptr<int> taken) -> base::Task {
      *taken = co_await play(kBuffers * 3);
    }(play, taken));
    auto sounds = [&]() -> base::Async<bool> {
      auto counted = heardBy(headphones);
      co_return (counted.sounding >= 12'800) && (counted.codec == "aac") && !counted.wrong;
    };
    if (!(co_await until(executor, kReadyAttempts, sounds))) {
      fail("nothing played before a recording");
      good = false;
    }
    good = (co_await recordFromHeadphones(
               executor, headphones, "msbc", fail,
               [&]() -> base::Async<bool> {
                 auto said = headphones.ask("voice");
                 base::logInfo("In a call, the headphones say: %s", said.c_str());
                 auto called = calledBy(headphones);
                 if ((called.sounding < 600) || (called.breaks > called.stalls) || called.missing ||
                     called.stray || (called.volume != 15)) {
                   fail("what played during a recording was not heard whole");
                   co_return false;
                 }
                 co_return true;
               })) &&
           good;
    (void)headphones.ask("listen");
    if (!(co_await until(executor, kReadyAttempts, sounds)) ||
        !(co_await until(executor, kReadyAttempts,
                         [&]() -> base::Async<bool> { co_return *taken >= 0; })) ||
        !*taken) {
      base::logError("The headphones say: %s", headphones.ask("stream").c_str());
      fail("what played did not go on after a recording");
      good = false;
    }
    good = (co_await heard("aac", "what played after a recording did not arrive whole")) && good;
  }
  if (auto told = toldTo(headphones); told.volume != 127) {
    base::logError("The headphones' volume is %u.", told.volume);
    fail("the headphones were not given the master volume");
    good = false;
  }
  if (!quiet || ((co_await volumeAnnounced(executor)) != quiet)) {
    fail("the bar announced a volume set on the computer");
    good = false;
  }
  if ((headphones.ask("volume 32") != "ok") || !(co_await follows(100.0 * 32 / 127))) {
    base::logError("The master volume is %.1f%%.", co_await masterVolume(audio));
    fail("the master volume did not follow the headphones' own");
    good = false;
  }
  if (auto announced = co_await volumeAnnounced(executor); !announced || (announced == quiet)) {
    fail("the bar did not announce a volume set on the headphones");
    good = false;
  }

  // Switched off while it plays, once some of it was heard, by when the compositor knows of it.
  (void)headphones.ask("listen");
  std::vector<window::MediaKey> keys;
  window::MediaSession player(executor, [&](window::MediaKey key) { keys.push_back(key); });
  player.report(window::MediaPlayback::kPlaying);
  auto playing = std::make_shared<int>(-1);
  executor.spawn([](auto play, std::shared_ptr<int> playing) -> base::Task {
    // Long enough to go on past the buttons.
    *playing = co_await play(kBuffers * 3);
  }(play, playing));
  (void)co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
    co_return heardBy(headphones).sounding >= 12'800;
  });

  // Their buttons, told apart by whether something plays, which they are told of.
  auto told = [&](const char *playing) -> base::Async<bool> {
    co_return co_await until(executor, 50, [&, playing]() -> base::Async<bool> {
      co_return toldTo(headphones).playing == playing;
    });
  };
  auto pressed = [&](const char *button, window::MediaKey key) -> base::Async<bool> {
    keys.clear();
    auto said = headphones.ask(std::string("press ") + button);
    co_return (said == "ok") &&
        (co_await until(executor, 50, [&]() -> base::Async<bool> { co_return !keys.empty(); })) &&
        (keys == std::vector{key});
  };
  auto buttons = co_await told("playing");
  buttons = (co_await pressed("pause", window::MediaKey::kPlayPause)) && buttons;
  player.report(window::MediaPlayback::kPaused);
  buttons = (co_await told("paused")) && buttons;
  buttons = (co_await pressed("next", window::MediaKey::kNext)) && buttons;
  buttons = (co_await pressed("play", window::MediaKey::kPlayPause)) && buttons;
  player.report(window::MediaPlayback::kPlaying);
  buttons = (co_await told("playing")) && buttons;
  keys.clear();
  if (buttons) {
    printf("  The headphones' buttons paused, skipped and played, and their volume is the "
           "computer's.\n");
  } else {
    base::logError("The headphones say: %s", headphones.ask("remote").c_str());
    fail("the headphones' buttons did not control what plays");
    good = false;
  }
  if (headphones.ask("sleep") != "ok") {
    fail("the headphones did not switch off");
  }
  if (!(co_await through(false))) {
    fail("sound stayed with headphones that are switched off");
    good = false;
  }
  if (!(co_await until(executor, kReadyAttempts,
                       [&]() -> base::Async<bool> { co_return !keys.empty(); })) ||
      (keys != std::vector{window::MediaKey::kPlayPause})) {
    base::logError("%zu key(s) came.", keys.size());
    fail("headphones that disconnected did not pause what played, once");
    good = false;
  } else {
    printf("  Switched off, the headphones paused what played.\n");
  }
  player.stop();
  if (!(co_await follows(speakers))) {
    base::logError("The master volume is %.1f%% and was %.1f%%.", co_await masterVolume(audio),
                   speakers);
    fail("the speakers' volume did not come back when the headphones were gone");
    good = false;
  }
  // The stream ends well where another output takes it, and is canceled where there is none.
  if (!(co_await until(executor, kReadyAttempts,
                       [&]() -> base::Async<bool> { co_return *playing >= 0; }))) {
    fail("a stream was left waiting when the headphones disconnected");
    good = false;
  }

  if ((headphones.ask("lead on") != "ok") || (headphones.ask("narrow on") != "ok") ||
      (headphones.ask("wake") != "ok") || !(co_await through(true))) {
    base::logError("The headphones say: %s", headphones.ask("stream").c_str());
    fail("sound did not move back to the headphones");
    good = false;
  } else {
    good =
        co_await heard("sbc", "what played over the stream the headphones set up did not arrive") &&
        good;
    // Without mSBC, over a hands-free service they connected; and again once they end a call.
    good = (co_await recordFromHeadphones(
               executor, headphones, "cvsd", fail,
               [&]() -> base::Async<bool> { co_return headphones.ask("hang-up") == "ok"; })) &&
           (co_await recordFromHeadphones(executor, headphones, "cvsd", fail, {})) && good;
  }
  (void)headphones.ask("lead off");
  (void)headphones.ask("narrow off");
  // The driver suspends it five seconds after the session ends, half of what this waits.
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        co_return heardBy(headphones).state == "open";
      }))) {
    base::logError("The headphones say: %s", headphones.ask("stream").c_str());
    fail("the headphones' stream was not suspended once nothing played");
    good = false;
  }

  // The volume that was changed is the headphones' own.
  if (before.ok()) {
    auto mute = audio.setMasterMutedRequest();
    mute.setMuted(before.results().getMuted());
    (void)co_await mute.send();
  }
  transport.close();
  co_return good;
}

// The Classic headphones: found by inquiry, paired from the service, connected again by themselves
// once they wake, before and after Bluetooth is turned off and on, and forgotten.
base::Async<bool> pairHeadphones(base::Executor &executor, rpc::Bluetooth::Client &controller,
                                 rpc::BluetoothDevices::Client &bluetooth, const std::string &name,
                                 const std::function<void(const char *)> &fail) {
  auto port = *controlPort(Simulated::kHeadphones);
  Peripheral headphones(port);
  if (!headphones.valid()) {
    fail("the headphones' control port would not connect");
    co_return false;
  }
  auto forget = [&](const Listed &held) -> base::Async<bool> {
    auto request = bluetooth.forgetRequest();
    auto address = request.initAddress();
    address.setBytes(capnp::Data::Reader(held.address.data(), held.address.size()));
    address.setType(held.type);
    co_return (co_await request.send()).ok();
  };
  if (auto stale = co_await listed(bluetooth, name, kHeadphonesName); stale.found) {
    (void)co_await forget(stale);
  }
  double speakers = -1;
  if (auto opened = co_await base::openService(executor, "audio"); opened.ok()) {
    base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
    rpc::Audio::Client audio(transport);
    transport.start();
    speakers = co_await masterVolume(audio);
    transport.close();
  }

  std::vector<uint8_t> address;
  auto scan = bluetooth.scanRequest();
  scan.setController(name.c_str());
  scan.setMilliseconds(kScanMilliseconds);
  auto scanned = co_await scan.send();
  if (scanned.ok()) {
    for (auto peer : scanned.results().getPeers()) {
      if (std::string_view(peer.getName().cStr()) == kHeadphonesName) {
        auto bytes = peer.getAddress().getBytes();
        address.assign(bytes.begin(), bytes.end());
        if ((peer.getDeviceClass() != 0x240418) || !peer.getConnectable() ||
            (peer.getAddress().getType() != ::BluetoothAddressType::PUBLIC)) {
          fail("the headphones were not heard as connectable headphones at a public address");
        }
      }
    }
  }
  if (address.empty()) {
    fail("an inquiry did not find the headphones");
    co_return false;
  }

  auto pairing = std::make_shared<Pairing>();
  executor.spawn(pairThrough(bluetooth, name, address, ::BluetoothAddressType::PUBLIC, pairing));
  if (!(co_await until(executor, kReconnectAttempts,
                       [pairing]() -> base::Async<bool> { co_return pairing->done; })) ||
      (pairing->status != SystemCallError::kSuccess)) {
    base::logError("Pairing with the headphones gave %ld.", static_cast<long>(pairing->status));
    fail("the headphones did not pair");
    co_return false;
  }
  auto connected = [&]() -> base::Async<bool> {
    co_return (co_await listed(bluetooth, name, kHeadphonesName)).connected &&
        (headphones.ask("state") == "ok connected=1 encrypted=1 bonded=1");
  };
  if (!(co_await until(executor, kReadyAttempts, connected))) {
    base::logError("The headphones say: %s", headphones.ask("state").c_str());
    fail("the paired headphones are not connected, encrypted and bonded");
  }
  bool linkKey = false;
  auto bonds = co_await controller.bondsRequest().send();
  if (bonds.ok()) {
    for (auto bond : bonds.results().getBonds()) {
      auto bytes = bond.getAddress().getBytes();
      if (std::vector<uint8_t>(bytes.begin(), bytes.end()) == address) {
        linkKey = bond.hasLinkKey() && (bond.getLinkKey().getValue().size() == 16) &&
                  !bond.hasPeerLongTermKey() && (bond.getDeviceClass() == 0x240418);
      }
    }
  }
  if (!linkKey) {
    fail("the controller holds no link key for the headphones");
  }
  printf("  Found the headphones by inquiry and paired with them.\n");
  (void)co_await playToHeadphones(executor, headphones, speakers, fail);

  // Switched off they disconnect; switched on they connect by themselves.
  auto cycle = [&](const char *what) -> base::Async<bool> {
    if (auto said = headphones.ask("wake"); said != "ok") {
      base::logError("The headphones, woken, say: %s", said.c_str());
      fail(what);
      co_return false;
    }
    if (!(co_await until(executor, kReconnectAttempts, connected))) {
      base::logError("The headphones say: %s", headphones.ask("state").c_str());
      fail(what);
      co_return false;
    }
    co_return true;
  };
  auto gone = [&]() -> base::Async<bool> {
    auto seen = co_await listed(bluetooth, name, kHeadphonesName);
    co_return seen.found && !seen.connected &&
        headphones.ask("state").starts_with("ok connected=0");
  };
  if ((headphones.ask("sleep") != "ok") || !(co_await until(executor, kReadyAttempts, gone))) {
    fail("the service did not see the headphones disconnect");
  }
  auto again = co_await cycle("the headphones did not connect again once they woke");

  // Disconnected and connected to by hand, with headphones that leave the stream to the computer.
  // They stay switched on meanwhile, as when a phone has them, and then refuse AAC, so the stream
  // is SBC.
  auto [disconnectedBy, parted] = bt({"disconnect", addressText(address)});
  if ((disconnectedBy != 0) || !(co_await until(executor, kReadyAttempts, gone))) {
    base::logError("bt disconnect exited with %d and printed: %s", disconnectedBy, parted.c_str());
    fail("bt disconnect did not disconnect the headphones");
  }
  auto join = [&](const char *codec, const char *what) -> base::Async<bool> {
    auto [connectedBy, joined] = bt({"connect", addressText(address)});
    if ((connectedBy != 0) || !(co_await until(executor, kReadyAttempts, connected)) ||
        !(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
          auto heard = heardBy(headphones);
          co_return (heard.state == "open") && (heard.codec == codec);
        }))) {
      base::logError("bt connect exited with %d and printed: %s", connectedBy, joined.c_str());
      base::logError("The headphones say: %s", headphones.ask("stream").c_str());
      fail(what);
      co_return false;
    }
    co_return true;
  };
  (void)headphones.ask("refuse on");
  if (co_await join("sbc",
                    "bt connect did not connect to the headphones and set their stream up")) {
    printf("  Disconnected and connected to the headphones by hand.\n");
  }
  (void)headphones.ask("refuse off");

#ifdef __x86_64__
  // Asleep, the computer lets them go, and waking does not take them back. The harness, which its
  // USB disk tells apart, wakes it; a display that cannot be suspended refuses.
  //
  // Waking resets a USB controller, which its driver then brings up again, so a connection is asked
  // for until it is taken.
  auto ready = [&]() -> base::Async<bool> {
    co_return (co_await listed(bluetooth, name, kHeadphonesName)).up &&
        (bt({"connect", addressText(address)}).first == 0);
  };
  struct stat harness = {};
  long refused = 0;
  if (!stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    base::logInfo("SUSPEND requested");
    if (power::suspend("the suite's Bluetooth test", refused)) {
      if (!(co_await until(executor, kReadyAttempts, gone))) {
        base::logError("The headphones say: %s", headphones.ask("state").c_str());
        fail("the headphones stayed connected to a computer that slept");
      } else if (!(co_await until(executor, kReconnectAttempts, ready))) {
        fail("the controller did not come up after a sleep");
      } else if (co_await join("aac", "the headphones could not be connected to after a sleep")) {
        printf("  Asleep, the computer let the headphones go, and connected to them once awake.\n");
      }
    } else if (refused != static_cast<long>(SystemCallError::kNoCall)) {
      base::logError("Suspending gave %ld.", refused);
      fail("the computer would not sleep with headphones connected");
    }
  }
#endif

  // Off and on, with their stream set up, the service hands back the bond it kept, which the
  // headphones connect with.
  for (auto off : {true, false}) {
    auto request = bluetooth.setOffRequest();
    request.setOff(off);
    (void)co_await request.send();
    if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
          auto seen = co_await listed(bluetooth, name, kHeadphonesName);
          co_return (seen.off == off) && (seen.up == !off) && !seen.connected;
        }))) {
      fail("Bluetooth did not turn off and on with the headphones paired");
    }
  }
  if (!(co_await until(executor, kReadyAttempts, gone))) {
    fail("the headphones stayed connected with Bluetooth off");
  }
  if ((co_await cycle("the headphones did not connect with the bond the service kept")) && again) {
    printf(
        "  The headphones connected again by themselves, also with the bond the service kept.\n");
  }

  auto held = co_await listed(bluetooth, name, kHeadphonesName);
  if (!(co_await forget(held)) || (co_await listed(bluetooth, name, kHeadphonesName)).found ||
      !(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        co_return headphones.ask("state").starts_with("ok connected=0");
      }))) {
    fail("the headphones were not forgotten and disconnected");
  }
  auto stranger = bluetooth.connectRequest();
  stranger.initAddress().setBytes(capnp::Data::Reader(address.data(), address.size()));
  if ((co_await stranger.send()).status() != SystemCallError::kNotFound) {
    fail("the service would connect to headphones it is not paired with");
  }
  (void)headphones.ask("unbond");
  co_return true;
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
    auto found = co_await request.send();
    if (found.ok() && found.results().getDevices().size()) {
      name = found.results().getDevices()[0].cStr();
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

  auto devicesChannel = co_await base::openService(executor, "bluetooth");
  if (!devicesChannel.ok()) {
    fail("the bluetooth service would not open");
    transport.stop();
    executor.stop();
    co_return;
  }
  base::rpc::Client devicesTransport(executor, devicesChannel.handles.service.take(),
                                     rpc::BluetoothDevices::kInterfaceId);
  rpc::BluetoothDevices::Client bluetooth(devicesTransport);
  devicesTransport.start();
  auto itemChannel = co_await base::openService(executor, "bar.bluetooth");
  if (!itemChannel.ok()) {
    fail("the bar's Bluetooth item would not open");
    devicesTransport.stop();
    transport.stop();
    executor.stop();
    co_return;
  }
  base::rpc::Client itemTransport(executor, itemChannel.handles.service.take(),
                                  rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(itemTransport);
  itemTransport.start();
  auto stop = [&] {
    itemTransport.stop();
    devicesTransport.stop();
    transport.stop();
    executor.stop();
  };

  // Describing waits while Sapphire resets the controller and reads what it supports.
  auto described = co_await controller.describeRequest().send();
  if (!described.ok()) {
    fail("the controller did not come up");
    stop();
    co_return;
  }
  auto controllerAddress = described.results().getAddress().getBytes();
  auto anyBit = false;
  for (auto byte : controllerAddress) {
    anyBit = anyBit || byte;
  }
  if ((controllerAddress.size() != 6) || !anyBit) {
    fail("the controller has no address");
  }
  if (!described.results().getLowEnergy()) {
    fail("the controller does not support LE");
  }
  printf("  %s is up: HCI version %u%s%s.\n", name.c_str(), described.results().getVersion(),
         described.results().getLowEnergy() ? ", LE" : "",
         described.results().getClassic() ? ", BR/EDR" : "");

  // The test media's data volume outlasts a run, so a mouse kept from an earlier run, which this
  // run's mouse never paired with, is forgotten first.
  if (auto stale = co_await listed(bluetooth, name); stale.found) {
    auto forget = bluetooth.forgetRequest();
    auto address = forget.initAddress();
    address.setBytes(capnp::Data::Reader(stale.address.data(), stale.address.size()));
    address.setType(stale.type);
    (void)co_await forget.send();
  }

  auto scan = bluetooth.scanRequest();
  scan.setController(name.c_str());
  scan.setMilliseconds(kScanMilliseconds);
  auto scanned = co_await scan.send();
  std::vector<uint8_t> mouseAddress;
  auto mouseType = ::BluetoothAddressType::PUBLIC;
  if (!scanned.ok()) {
    fail("the scan failed");
  } else {
    bool heard = false;
    for (auto peer : scanned.results().getPeers()) {
      if (std::string_view(peer.getName().cStr()) != kMouseName) {
        continue;
      }
      heard = true;
      auto bytes = peer.getAddress().getBytes();
      mouseAddress.assign(bytes.begin(), bytes.end());
      mouseType = peer.getAddress().getType();
      if (peer.getAppearance() != 0x03c2) {
        fail("the mouse did not advertise its appearance");
      }
      bool hidService = false;
      for (auto service : peer.getServices()) {
        hidService = hidService || (service == 0x1812);
      }
      if (!hidService) {
        fail("the mouse did not advertise the HID service");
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
    stop();
    co_return;
  }

  // Pairing as a person does, from the bar item: its pairing menu scans as it is shown and offers
  // the mouse, and choosing it publishes the mouse's HID device, which HidPointer binds, and the
  // service keeps it.
  auto showing = item.openedRequest();
  showing.setMenu("pair");
  (void)co_await showing.send();
  BarEntry offered;
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        offered = co_await barEntry(item, "pair", kMouseName);
        co_return offered.enabled;
      }))) {
    fail("the bar's pairing menu did not offer the mouse");
    stop();
    co_return;
  }
  if (offered.detail.find("Mouse") == std::string::npos) {
    fail("the bar's pairing menu did not say the mouse is a mouse");
  }
  auto choose = item.activateRequest();
  choose.setEntry(offered.identifier.c_str());
  if (!(co_await choose.send()).ok()) {
    fail("the bar's pairing menu would not pair with the mouse");
    stop();
    co_return;
  }
  Listed mouse;
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        mouse = co_await listed(bluetooth, name);
        co_return mouse.found &&mouse.connected && !mouse.device.empty();
      }))) {
    fail("pairing with the mouse from the bar failed");
    stop();
    co_return;
  }
  if ((mouse.controller != name) || (mouse.address != mouseAddress) || (mouse.type != mouseType)) {
    fail("the paired mouse is not listed with the address the scan heard and its controller");
  }
  // The simulated mouse's battery starts at 60%.
  BarEntry paired;
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        paired = co_await barEntry(item, "devices", kMouseName);
        co_return !paired.identifier.empty() && (paired.detail == "Connected, 60%");
      }))) {
    base::logError("The bar item lists the mouse as \"%s\".", paired.detail.c_str());
    fail("the bar item does not list the paired mouse as connected with its battery");
  }
  printf("  Paired with the mouse from the bar, published as %s.\n", mouse.device.c_str());

  auto bonds = co_await controller.bondsRequest().send();
  bool bonded = false;
  if (bonds.ok()) {
    for (auto bond : bonds.results().getBonds()) {
      auto bytes = bond.getAddress().getBytes();
      if (std::vector<uint8_t>(bytes.begin(), bytes.end()) != mouseAddress) {
        continue;
      }
      auto key = bond.getPeerLongTermKey();
      bonded = bond.hasPeerLongTermKey() && (key.getValue().size() == 16) &&
               key.getSecureConnections() && !key.getEdiv() && !key.getRand();
    }
  }
  if (!bonded) {
    fail("the controller holds no LE Secure Connections bond for the mouse");
  }

  // bt lists it as the service does.
  auto [listedBy, shown] = bt({});
  if ((listedBy != 0) || (shown.find(kMouseName) == std::string::npos) ||
      (shown.find(addressText(mouseAddress) + " random  connected as " + mouse.device +
                  ", battery 60%") == std::string::npos)) {
    base::logError("bt exited with %d and printed: %s", listedBy, shown.c_str());
    fail("bt did not list the mouse as connected");
  }

  auto pointer = co_await pointerOf(executor, mouse.device);
  if (pointer.empty()) {
    fail("no pointer driver bound the mouse's HID device");
  } else {
    printf("  The mouse is %s.\n", pointer.c_str());
  }

  auto port = *controlPort(Simulated::kMouse);
  Peripheral steer(port);
  if (!steer.valid()) {
    fail("the mouse's control port would not connect");
    stop();
    co_return;
  }
  auto state = steer.ask("state");
  if (state != "ok connected=1 encrypted=1 subscribed=1 bonded=1") {
    base::logError("The mouse says: %s", state.c_str());
    fail("the mouse is not connected, encrypted, subscribed and bonded");
  }

  // A report the mouse sends moves the driver's count.
  auto reported = [&](const char *report) -> base::Async<bool> {
    auto before = co_await reports(controller);
    if (steer.ask(report) != "ok") {
      co_return false;
    }
    co_return co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
      co_return (co_await reports(controller)) > before;
    });
  };
  if (!(co_await reported("report 1 10 -5 1 0"))) {
    fail("the mouse's report did not arrive");
  }
  (void)co_await programReaches(executor, mouse.device, fail);

  // The battery the mouse notifies reaches the service and the bar.
  if (steer.ask("battery 35") != "ok") {
    fail("the mouse would not change its battery");
  }
  if (!(co_await until(executor, kReadyAttempts, [&]() -> base::Async<bool> {
        auto seen = co_await listed(bluetooth, name);
        co_return (seen.battery == 35) &&
            ((co_await barEntry(item, "devices", kMouseName)).detail == "Connected, 35%");
      }))) {
    fail("the mouse's battery notification did not reach the service and the bar");
  }

  auto mouseSays = [&](const char *prefix) -> base::Async<bool> {
    co_return steer.ask("state").starts_with(prefix);
  };
  auto listedAs = [&](std::function<bool(const Listed &)> holds) {
    return [&bluetooth, &name, holds]() -> base::Async<bool> {
      co_return holds(co_await listed(bluetooth, name));
    };
  };

  // Asleep it disconnects; awake it advertises to the bonded host, which connects again.
  if (steer.ask("sleep") != "ok") {
    fail("the mouse would not sleep");
  }
  if (!(co_await until(executor, kReadyAttempts, listedAs([](const Listed &seen) {
                         return !seen.connected && (seen.battery < 0);
                       })))) {
    fail("the service did not see the mouse disconnect, and its battery go unknown");
  }
  if (steer.ask("wake") != "ok") {
    fail("the mouse would not wake");
  }
  if (!(co_await until(executor, kReconnectAttempts,
                       listedAs([](const Listed &seen) { return seen.connected; })))) {
    fail("the mouse did not connect again once it woke");
  } else {
    auto again = co_await listed(bluetooth, name);
    if (again.device != mouse.device) {
      fail("the mouse came back under another device");
    }
    if (!(co_await until(executor, kReadyAttempts,
                         listedAs([](const Listed &seen) { return seen.battery == 35; })))) {
      fail("the mouse's battery was not read again once it woke");
    }
    if (!(co_await reported("report 0 3 3 0 0"))) {
      fail("a report after the mouse woke did not arrive");
    }
    printf("  The mouse slept, woke and connected again as %s.\n", again.device.c_str());
  }

  // Off, the controller drops the mouse and loses its bond; on, the service hands the bond back
  // from the key agent, as it does when the controller comes up at boot.
  auto off = bluetooth.setOffRequest();
  off.setOff(true);
  if (!(co_await off.send()).ok()) {
    fail("turning Bluetooth off failed");
  }
  if (!(co_await until(executor, kReadyAttempts, listedAs([](const Listed &seen) {
                         return seen.off && !seen.up && !seen.connected;
                       })))) {
    fail("the service did not list Bluetooth off, with the mouse disconnected");
  }
  if (!(co_await until(executor, kReadyAttempts, [&]() { return mouseSays("ok connected=0"); }))) {
    fail("the mouse stayed connected with Bluetooth off");
  }
  auto on = bluetooth.setOffRequest();
  on.setOff(false);
  if (!(co_await on.send()).ok()) {
    fail("turning Bluetooth on failed");
  }
  if (!(co_await until(executor, kReadyAttempts,
                       listedAs([](const Listed &seen) { return !seen.off && seen.up; })))) {
    fail("the controller did not come up when Bluetooth was turned on");
  }
  if (steer.ask("wake") != "ok") {
    fail("the mouse would not wake");
  }
  if (!(co_await until(executor, kReconnectAttempts, listedAs([](const Listed &seen) {
                         return seen.connected && !seen.device.empty();
                       })))) {
    fail("the mouse did not connect with the bond the service kept");
  } else {
    auto restored = co_await listed(bluetooth, name);
    if (steer.ask("state") != "ok connected=1 encrypted=1 subscribed=1 bonded=1") {
      fail("the mouse is not encrypted and subscribed with the bond the service kept");
    }
    if ((co_await pointerOf(executor, restored.device)).empty()) {
      fail("no pointer driver bound the mouse's device once Bluetooth was back on");
    }
    if (!(co_await reported("report 0 -2 2 0 0"))) {
      fail("a report once Bluetooth was back on did not arrive");
    }
    printf("  Turned off and on, Bluetooth took the mouse's kept bond back, and the mouse "
           "connected as %s.\n",
           restored.device.c_str());
  }

  // Forgotten, the mouse is disconnected, and its bond gone from the controller and the service.
  if (auto [forgotBy, said] = bt({"forget", addressText(mouseAddress)}); forgotBy != 0) {
    base::logError("bt forget exited with %d and printed: %s", forgotBy, said.c_str());
    fail("bt forget failed");
  }
  if ((co_await listed(bluetooth, name)).found) {
    fail("the service still lists the forgotten mouse");
  }
  auto remaining = co_await controller.bondsRequest().send();
  auto kept = !remaining.ok();
  if (remaining.ok()) {
    // Headphones an interrupted run left paired are forgotten later.
    for (auto bond : remaining.results().getBonds()) {
      auto bytes = bond.getAddress().getBytes();
      kept = kept || std::ranges::equal(bytes, mouseAddress);
    }
  }
  if (kept) {
    fail("the controller kept the forgotten mouse's bond");
  }
  if (!(co_await until(executor, kReadyAttempts, [&]() { return mouseSays("ok connected=0"); }))) {
    fail("the forgotten mouse stayed connected");
  } else {
    printf("  Forgotten, the mouse was disconnected and its bond dropped.\n");
  }
  if (!(co_await barEntry(item, "devices", kMouseName)).identifier.empty()) {
    fail("the bar item still lists the forgotten mouse");
  }

  if (controlPort(Simulated::kKeyboard)) {
    (void)co_await pairKeyboard(executor, controller, bluetooth, name, fail);
  }
  if (controlPort(Simulated::kPhone)) {
    (void)co_await hearPhone(executor, controller, fail);
  }
  if (controlPort(Simulated::kHeadphones)) {
    (void)co_await pairHeadphones(executor, controller, bluetooth, name, fail);
  }

  stop();
}
} // namespace
} // namespace desktop::bluetooth_test

int useBluetooth() {
  using namespace desktop::bluetooth_test;
  if (!controlPort(Simulated::kMouse)) {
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
