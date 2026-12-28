/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   bt
 *   Desktop Bluetooth Utilities
 **********************************************************/
#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <bluetooth.capnp.h>
#include <bluetoothdevices.capnp.h>
#include <bluetoothdevices.rpc.h>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Shows and changes what the bluetooth service keeps: each controller, the devices paired with and
// whether they are connected. `bt scan` lists the devices a controller hears, `bt pair` pairs
// with one and keeps its bond, `bt connect` and `bt disconnect` connect to an audio device and
// disconnect it, `bt forget` forgets a device, and `bt off` and `bt on` turn Bluetooth off and on.
// See drivers/bluetooth.md.
namespace {
using namespace desktop;

constexpr unsigned kDefaultScanSeconds = 5;
constexpr unsigned kLongestScanSeconds = 60;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: bt [status]\n");
  fprintf(out, "       bt scan [SECONDS] [--controller NAME]\n");
  fprintf(out, "       bt pair ADDRESS [random | public] [--controller NAME]\n");
  fprintf(out, "       bt connect | disconnect ADDRESS\n");
  fprintf(out, "       bt forget ADDRESS\n");
  fprintf(out, "       bt on | off\n");
  fprintf(out, "  status   show the controllers and paired devices (the default)\n");
  fprintf(
      out,
      "  scan     list the devices heard in SECONDS (default 5, at most 60), strongest first\n");
  fprintf(out, "  pair     pair with a device at an address scan shows. A keyboard's\n");
  fprintf(out, "           passkey appears on screen to type on the keyboard. Without random or\n");
  fprintf(out, "           public, an address with its two highest bits set is random.\n");
  fprintf(out, "  connect, disconnect\n");
  fprintf(out, "           connect to a paired audio device, or disconnect it\n");
  fprintf(out, "  forget   remove a paired device\n");
  fprintf(out, "  on, off  turn Bluetooth on or off; this persists across restarts\n");
  fprintf(out,
          "  --controller NAME  the controller to use, such as bluetooth/0 (default: the first)\n");
  return status;
}

std::string text(::BluetoothAddress::Reader address) {
  auto bytes = address.getBytes();
  std::string written;
  char digits[4];
  for (size_t i = 0; i < bytes.size(); ++i) {
    snprintf(digits, sizeof(digits), i ? ":%02x" : "%02x", bytes[i]);
    written += digits;
  }
  return written;
}

std::optional<std::array<uint8_t, 6>> parse(std::string_view written) {
  if (written.size() != 17) {
    return std::nullopt;
  }
  std::array<uint8_t, 6> bytes{};
  for (size_t i = 0; i < bytes.size(); ++i) {
    const char *at = written.data() + i * 3;
    if (i && at[-1] != ':') {
      return std::nullopt;
    }
    unsigned value = 0;
    auto [end, error] = std::from_chars(at, at + 2, value, 16);
    if ((error != std::errc()) || (end != at + 2)) {
      return std::nullopt;
    }
    bytes[i] = static_cast<uint8_t>(value);
  }
  return bytes;
}

// The HID service's UUID, which HID devices advertise.
constexpr uint16_t kHidService = 0x1812;

// What a device's GAP appearance says it is, for the common ones.
const char *appearanceName(uint16_t appearance) {
  switch (appearance) {
  case 0x03c1:
    return "keyboard";
  case 0x03c2:
    return "mouse";
  case 0x03c3:
    return "joystick";
  case 0x03c4:
    return "gamepad";
  case 0x03c5:
    return "tablet";
  default:
    break;
  }
  switch (appearance >> 6) {
  case 0x01:
    return "phone";
  case 0x02:
    return "computer";
  case 0x03:
    return "watch";
  case 0x0f:
    return "input device";
  case 0x25:
    return "audio";
  default:
    return "";
  }
}

// Whether a Classic device's class says it is an audio device.
bool isAudio(uint32_t deviceClass) { return ((deviceClass >> 8) & 0x1f) == 0x04; }

const char *failureText(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
    return "no such controller or device; scan first to find a device";
  case SystemCallError::kNotReady:
    return "Bluetooth is off, or the controller is not up";
  case SystemCallError::kTimedOut:
    return "the device did not connect";
  case SystemCallError::kAccessDenied:
    return "pairing failed; check the passkey, and forget the device first if it was paired before";
  case SystemCallError::kCanceled:
    return "pairing was canceled";
  case SystemCallError::kRemote:
    return "answer this at the computer";
  case SystemCallError::kBadFormat:
    return "the device is not a mouse, a keyboard or an audio device";
  case SystemCallError::kInvalid:
    return "not a valid address";
  default:
    return nullptr;
  }
}

int fail(const char *what, SystemCallError status) {
  if (auto reason = failureText(status)) {
    fprintf(stderr, "bt: %s: %s.\n", what, reason);
  } else {
    fprintf(stderr, "bt: %s failed (%ld).\n", what, static_cast<long>(status));
  }
  return 1;
}

void showStatus(::BluetoothDevices::StatusResults::Reader status) {
  if (status.getOff()) {
    printf("Bluetooth is off.\n");
  }
  if (!status.getControllers().size()) {
    printf("No controller.\n");
  }
  for (auto controller : status.getControllers()) {
    printf("%s  %s  %s\n", controller.getName().cStr(),
           controller.hasAddress() ? text(controller.getAddress()).c_str() : "-",
           controller.getUp() ? "up" : "off");
  }
  if (!status.getDevices().size()) {
    printf("No paired devices.\n");
    return;
  }
  printf("Paired devices\n");
  for (auto device : status.getDevices()) {
    std::string state;
    if (!device.getController().size()) {
      state = "controller not present";
    } else if (device.getConnected()) {
      state = "connected";
      if (device.getDevice().size()) {
        state += std::string(" as ") + device.getDevice().cStr();
      }
      if (device.getBattery() >= 0) {
        state += ", battery " + std::to_string(device.getBattery()) + "%";
      }
    } else {
      state = "not connected";
    }
    printf("    %-24s  %s %s  %s%s\n",
           device.getName().size() ? device.getName().cStr() : "(unnamed)",
           text(device.getAddress()).c_str(),
           device.getAddress().getType() == ::BluetoothAddressType::RANDOM ? "random" : "public",
           state.c_str(), device.getAutoConnect() ? "" : ", not connected automatically");
  }
}

// The command's words, less --controller NAME, which `controller` takes.
bool takeController(std::vector<std::string> &arguments, std::string &controller) {
  for (size_t index = 0; index < arguments.size(); ++index) {
    if (arguments[index] != "--controller") {
      continue;
    }
    if (index + 1 >= arguments.size()) {
      return false;
    }
    controller = arguments[index + 1];
    arguments.erase(arguments.begin() + static_cast<long>(index),
                    arguments.begin() + static_cast<long>(index) + 2);
    return true;
  }
  return true;
}

base::Async<int> run(base::Executor &executor, std::vector<std::string> arguments) {
  std::string controller;
  if (!takeController(arguments, controller)) {
    co_return usage(1);
  }
  auto command = arguments.empty() ? std::string("status") : arguments[0];
  if ((command == "--help") || (command == "-h")) {
    co_return usage(0);
  }

  auto opened = co_await base::openService(executor, "bluetooth");
  if (!opened.ok()) {
    fprintf(stderr, "bt: no bluetooth service (%ld).\n", static_cast<long>(opened.status()));
    co_return 1;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::BluetoothDevices::kInterfaceId);
  rpc::BluetoothDevices::Client bluetooth(transport);
  transport.start();

  int status = 0;
  if ((command == "status") && (arguments.size() <= 1)) {
    auto answered = co_await bluetooth.statusRequest().send();
    if (!answered.ok()) {
      status = fail("status", answered.status());
    } else {
      showStatus(answered.results());
    }
  } else if ((command == "scan") && (arguments.size() <= 2)) {
    unsigned seconds = kDefaultScanSeconds;
    if (arguments.size() == 2) {
      auto [end, error] =
          std::from_chars(arguments[1].data(), arguments[1].data() + arguments[1].size(), seconds);
      if ((error != std::errc()) || (end != arguments[1].data() + arguments[1].size()) ||
          !seconds || (seconds > kLongestScanSeconds)) {
        transport.stop();
        co_return usage(1);
      }
    }
    auto request = bluetooth.scanRequest();
    request.setController(controller);
    request.setMilliseconds(seconds * 1000);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      status = fail("scan", answered.status());
    } else {
      auto peers = answered.results().getPeers();
      std::vector<unsigned> order(peers.size());
      for (unsigned i = 0; i < order.size(); ++i) {
        order[i] = i;
      }
      std::sort(order.begin(), order.end(),
                [&](unsigned a, unsigned b) { return peers[a].getRssi() > peers[b].getRssi(); });
      for (auto index : order) {
        auto peer = peers[index];
        // One that lists the HID service without an appearance is an input device too.
        const char *kind = appearanceName(peer.getAppearance());
        for (auto service : peer.getServices()) {
          if (!*kind && (service == kHidService)) {
            kind = "input device";
          }
        }
        if (isAudio(peer.getDeviceClass())) {
          kind = "audio";
        }
        printf("%-24s  %s %s  %4d dBm  %s%s\n",
               peer.getName().size() ? peer.getName().cStr() : "(unnamed)",
               text(peer.getAddress()).c_str(),
               peer.getAddress().getType() == ::BluetoothAddressType::RANDOM ? "random" : "public",
               peer.getRssi(), kind, peer.getConnectable() ? "" : "  not connectable");
      }
    }
  } else if ((command == "pair") && (arguments.size() >= 2) && (arguments.size() <= 3)) {
    auto bytes = parse(arguments[1]);
    std::optional<bool> random;
    if (arguments.size() == 3) {
      if ((arguments[2] == "random") || (arguments[2] == "public")) {
        random = arguments[2] == "random";
      } else {
        bytes.reset();
      }
    }
    if (!bytes) {
      transport.stop();
      co_return usage(1);
    }
    auto request = bluetooth.pairRequest();
    request.setController(controller);
    auto address = request.initAddress();
    address.setBytes(capnp::Data::Reader(bytes->data(), bytes->size()));
    address.setType(random.value_or(((*bytes)[0] & 0xc0) == 0xc0) ? ::BluetoothAddressType::RANDOM
                                                                  : ::BluetoothAddressType::PUBLIC);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      status = fail("pair", answered.status());
    } else {
      printf("Paired with %s.\n", arguments[1].c_str());
    }
  } else if (((command == "forget") || (command == "connect") || (command == "disconnect")) &&
             (arguments.size() == 2)) {
    auto bytes = parse(arguments[1]);
    if (!bytes) {
      transport.stop();
      co_return usage(1);
    }
    // The device's address type is the one the service lists it with.
    auto listed = co_await bluetooth.statusRequest().send();
    std::optional<::BluetoothAddressType> type;
    if (listed.ok()) {
      for (auto device : listed.results().getDevices()) {
        auto held = device.getAddress().getBytes();
        if (std::equal(held.begin(), held.end(), bytes->begin(), bytes->end())) {
          type = device.getAddress().getType();
        }
      }
    }
    if (!type) {
      fprintf(stderr, "bt: %s: %s is not paired.\n", command.c_str(), arguments[1].c_str());
      status = 1;
    } else {
      auto fill = [&](::BluetoothAddress::Builder address) {
        address.setBytes(capnp::Data::Reader(bytes->data(), bytes->size()));
        address.setType(*type);
      };
      auto ended = SystemCallError::kSuccess;
      const char *said = "Forgot";
      if (command == "forget") {
        auto request = bluetooth.forgetRequest();
        fill(request.initAddress());
        ended = (co_await request.send()).status();
      } else if (command == "connect") {
        auto request = bluetooth.connectRequest();
        fill(request.initAddress());
        ended = (co_await request.send()).status();
        said = "Connected to";
      } else {
        auto request = bluetooth.disconnectRequest();
        fill(request.initAddress());
        ended = (co_await request.send()).status();
        said = "Disconnected";
      }
      if (ended == SystemCallError::kNotFound) {
        fprintf(stderr, "bt: %s: %s is not an audio device, or Bluetooth is off.\n",
                command.c_str(), arguments[1].c_str());
        status = 1;
      } else if (ended != SystemCallError::kSuccess) {
        status = fail(command.c_str(), ended);
      } else {
        printf("%s %s.\n", said, arguments[1].c_str());
      }
    }
  } else if (((command == "on") || (command == "off")) && (arguments.size() == 1)) {
    auto request = bluetooth.setOffRequest();
    request.setOff(command == "off");
    auto answered = co_await request.send();
    if (!answered.ok()) {
      status = fail(command.c_str(), answered.status());
    }
  } else {
    status = usage(1);
  }
  transport.stop();
  co_return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "bt: no executor.\n");
    return 1;
  }
  int status = 0;
  auto start = [&]() -> base::Task {
    status = co_await run(executor, std::vector<std::string>(argv + 1, argv + argc));
    executor.stop();
  };
  executor.spawn(start());
  executor.run();
  executor.drain();
  return status;
}
