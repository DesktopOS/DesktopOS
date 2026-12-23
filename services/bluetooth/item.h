/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth on the bar
 *   Desktop Bluetooth Service
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <bar/item.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// What the bar item the bluetooth service publishes as `bar.bluetooth` shows
// (library/bar/README.md): the icon and its tooltip, the paired devices, and the devices a scan
// heard that the driver can pair with. Kept apart from the service, which fills in the devices and
// acts on what is chosen, so it is tested on the build machine. See
// drivers/bluetooth.md#the-bar-item.
namespace desktop::bluetooth_service {

class Picker {
public:
  // A device the settings list as paired.
  struct Device {
    // As the settings write it: lowercase hexadecimal separated by colons.
    std::string address;
    std::string name;
    bool connected = false;
    bool random = false;
    // Its battery's charge in percent, or -1 while not connected or for one that does not say.
    int battery = -1;
    // Whether it is an audio device its controller, being up, can connect to.
    bool audio = false;
  };

  // A peer a scan heard.
  struct Found {
    std::array<uint8_t, 6> address{};
    bool random = false;
    std::string name;
    int8_t rssi = 0;
    uint16_t appearance = 0;
    bool connectable = false;
    // Whether its advertisement lists the HID service.
    bool hidService = false;
    // The class of device a Classic peer gave, or zero.
    uint32_t deviceClass = 0;
  };

  // What the service reports: whether there is a controller and it is up, whether Bluetooth is
  // off, and the paired devices.
  bool controller = false, up = false, off = false;
  std::vector<Device> devices;

  // The picker's own: what the last scan heard that can be paired with, whether a scan or a
  // command is under way, the device being paired with, the address of the one being connected to,
  // and what the last command left to say, which the menus show until the next.
  std::vector<Found> found;
  std::string pairing;
  std::string connecting;
  std::string message;
  bool busy = false, scanning = false, scanned = false;

  // The menus: the paired devices, which the icon opens; the devices to pair with, which scans as
  // it is shown; and one for each paired device.
  static constexpr const char *kDevices = "devices";
  static constexpr const char *kPair = "pair";
  static std::string deviceMenu(size_t index) { return "device-" + std::to_string(index); }

  // How long a scan for devices to pair with listens, in milliseconds.
  static constexpr uint32_t kScan = 6000;

  bool available() const { return controller && up && !off; }

  // What GAP's appearance says a device is, for the HID devices the driver serves; empty for any
  // other, or none.
  static std::string kindOf(uint16_t appearance) {
    if ((appearance >> 6) != kHidCategory) {
      return {};
    }
    switch (appearance & 0x3f) {
    case 1:
      return "Keyboard";
    case 2:
      return "Mouse";
    case 3:
      return "Joystick";
    case 4:
      return "Gamepad";
    case 5:
      return "Tablet";
    case 7:
      return "Pen";
    case 9:
      return "Touchpad";
    case 10:
      return "Remote";
    default:
      return "Input device";
    }
  }

  // A name as the bar shows it: a device's own text, without the control characters a single-line
  // control cannot show.
  static std::string printable(const std::string &name) {
    std::string shown;
    for (unsigned char c : name) {
      if (c >= 0x20 && c != 0x7f) {
        shown += static_cast<char>(c);
      }
    }
    return shown;
  }

  static std::string text(const std::array<uint8_t, 6> &address) {
    char written[18];
    snprintf(written, sizeof(written), "%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1],
             address[2], address[3], address[4], address[5]);
    return written;
  }

  // What a Classic peer's class of device says it is, for the audio devices the driver pairs with;
  // empty for any other, or none.
  static std::string audioKindOf(uint32_t deviceClass) {
    constexpr uint32_t kAudioVideo = 0x04;
    if (((deviceClass >> 8) & 0x1f) != kAudioVideo) {
      return {};
    }
    switch ((deviceClass >> 2) & 0x3f) {
    case 1:
      return "Headset";
    case 5:
      return "Speaker";
    case 6:
      return "Headphones";
    default:
      return "Audio device";
    }
  }

  // What the bar says a device is: what its class of device or its appearance says, or for one that
  // lists the HID service without saying more, an input device.
  static std::string kindOf(const Found &peer) {
    if (auto audio = audioKindOf(peer.deviceClass); !audio.empty()) {
      return audio;
    }
    auto kind = kindOf(peer.appearance);
    return kind.empty() && peer.hidService ? "Input device" : kind;
  }

  // Keeps what a scan heard that can be paired with, strongest first: devices that accept a
  // connection, give a name, say they are audio devices, by their class of device, or HID devices,
  // by their appearance or by listing the HID service, as HID over GATT asks them to, and are not
  // paired already. The driver serves only those, so phones, watches and the many things that say
  // nothing of themselves are left out.
  void heard(std::vector<Found> peers) {
    found.clear();
    for (auto &peer : peers) {
      auto paired = std::ranges::any_of(
          devices, [&](const Device &device) { return device.address == text(peer.address); });
      if (peer.connectable && !printable(peer.name).empty() && !kindOf(peer).empty() && !paired) {
        found.push_back(std::move(peer));
      }
    }
    std::ranges::stable_sort(
        found, [](const Found &one, const Found &other) { return one.rssi > other.rssi; });
    scanned = true;
  }

  std::string status() const {
    if (off) {
      return "Bluetooth is off";
    }
    if (!up) {
      return "Bluetooth is unavailable";
    }
    std::string connected;
    for (const auto &device : devices) {
      if (device.connected) {
        connected += (connected.empty() ? "" : ", ") + nameOf(device) +
                     (device.battery >= 0 ? " (" + charge(device) + ")" : "");
      }
    }
    if (!connected.empty()) {
      return "Connected to " + connected;
    }
    return devices.empty() ? "No devices paired" : "No devices connected";
  }

  // The icon, gray while nothing is connected and struck through while off; its tooltip; and the
  // menus. Absent without a controller.
  bar::State state() const {
    bar::State state;
    if (!controller) {
      return state;
    }
    state.shown = true;
    state.name = "Bluetooth";
    state.icon.picture = off ? bar::Picture::BluetoothOff : bar::Picture::Bluetooth;
    state.icon.value =
        std::ranges::any_of(devices, [](const Device &device) { return device.connected; }) ? 1 : 0;
    state.tooltip = status();
    state.popup = bar::Popup::Menus;
    state.menus = {devicesMenu(), pairMenu()};
    for (size_t index = 0; index < devices.size(); ++index) {
      state.menus.push_back(deviceDetails(index, devices[index]));
    }
    return state;
  }

  // The menu the icon opens: turning Bluetooth off and on, the paired devices, and pairing another.
  // Its rows stay open, to show what they started.
  bar::Menu devicesMenu() const {
    bar::Menu menu{kDevices, {}, kWidth, 0};
    auto &rows = menu.entries;
    rows.push_back(bar::Entry::action("toggle-bluetooth",
                                      off ? "Turn Bluetooth On" : "Turn Bluetooth Off", !busy));
    rows.push_back(bar::Entry::note("bluetooth-status", status()));
    if (!message.empty()) {
      rows.push_back(bar::Entry::note("bluetooth-message", message));
    }
    rows.push_back(bar::Entry::separator("paired"));
    if (devices.empty()) {
      rows.push_back(bar::Entry::note("none-paired", "No devices paired"));
    }
    for (size_t index = 0; index < devices.size(); ++index) {
      const auto &device = devices[index];
      auto row = bar::Entry::opening("device-" + std::to_string(index), nameOf(device),
                                     deviceMenu(index), !busy);
      row.detail = stateOf(device);
      rows.push_back(std::move(row));
    }
    rows.push_back(bar::Entry::separator("pairing"));
    rows.push_back(bar::Entry::opening("pair-device", "Pair a Device…", kPair, available()));
    for (auto &row : rows) {
      row.stays = true;
    }
    return menu;
  }

  // The devices a scan heard to pair with, each pairing when chosen, and scanning again. Its rows
  // stay open, to show the pairing.
  bar::Menu pairMenu() const {
    bar::Menu menu{kPair, {}, kWidth, kRows};
    auto &rows = menu.entries;
    auto acting = available() && !busy && !scanning;
    std::string status;
    if (!available()) {
      status = this->status();
    } else if (busy && !pairing.empty()) {
      status = "Pairing with " + pairing + "…";
    } else if (scanning) {
      status = "Looking for devices…";
    } else if (scanned && found.empty()) {
      status = "No devices found";
    } else {
      status = "Choose a device in pairing mode";
    }
    rows.push_back(bar::Entry::note("pair-status", status));
    if (!message.empty()) {
      rows.push_back(bar::Entry::note("pair-message", message));
    }
    rows.push_back(bar::Entry::separator("found"));
    for (size_t index = 0; index < found.size(); ++index) {
      const auto &peer = found[index];
      auto kind = kindOf(peer);
      rows.push_back(bar::Entry::action(
          "pair-" + std::to_string(index), printable(peer.name), acting, bar::Mark::None,
          (kind.empty() ? "" : kind + ", ") + std::to_string(peer.rssi) + " dBm"));
    }
    rows.push_back(bar::Entry::separator("pair-actions"));
    rows.push_back(bar::Entry::action("rescan", "Scan Again", acting));
    for (auto &row : rows) {
      row.stays = true;
    }
    return menu;
  }

  // A paired device: its address, whether it is connected, connecting to an audio device or
  // disconnecting it, whose row stays to show what came of it, and forgetting it, which closes the
  // menu, since the device leaves it.
  bar::Menu deviceDetails(size_t index, const Device &device) const {
    bar::Menu menu{deviceMenu(index), {}, kWidth, 0};
    menu.entries.push_back(bar::Entry::note("device-name", nameOf(device)));
    menu.entries.push_back(bar::Entry::note("device-address", "Address " + device.address));
    menu.entries.push_back(bar::Entry::note("device-state", device.address == connecting
                                                                ? "Connecting…"
                                                            : device.connected ? "Connected"
                                                                               : "Not connected"));
    if (device.connected && (device.battery >= 0)) {
      menu.entries.push_back(bar::Entry::note("device-battery", "Battery " + charge(device)));
    }
    if (!message.empty()) {
      menu.entries.push_back(bar::Entry::note("device-message", message));
    }
    menu.entries.push_back(bar::Entry::separator("device-actions"));
    if (device.audio) {
      auto number = std::to_string(index);
      menu.entries.push_back(device.connected
                                 ? bar::Entry::action("disconnect-" + number, "Disconnect", !busy)
                                 : bar::Entry::action("connect-" + number, "Connect", !busy));
      menu.entries.back().stays = true;
    }
    menu.entries.push_back(
        bar::Entry::action("forget-" + std::to_string(index), "Forget This Device", !busy));
    return menu;
  }

  // Whether a device is connected, with its battery's charge when it says.
  static std::string stateOf(const Device &device) {
    if (!device.connected) {
      return "Not connected";
    }
    return device.battery >= 0 ? "Connected, " + charge(device) : "Connected";
  }

  static std::string charge(const Device &device) { return std::to_string(device.battery) + "%"; }

  static std::string nameOf(const Device &device) {
    auto name = printable(device.name);
    return name.empty() ? device.address : name;
  }

  // The menus' width, and the rows the pairing menu makes room for as a scan's devices arrive.
  static constexpr uint16_t kWidth = 360;
  static constexpr uint16_t kRows = 10;

private:
  // GAP's appearance category for human interface devices.
  static constexpr uint16_t kHidCategory = 0x0f;
};

} // namespace desktop::bluetooth_service
