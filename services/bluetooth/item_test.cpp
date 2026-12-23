/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth on the bar
 *   Desktop Bluetooth Service
 **********************************************************/
#include "item.h"

#include <cstdio>

// The bar's Bluetooth on the build machine: its icon and tooltip, which rows of its menus are
// enabled, and which devices a scan offers to pair with.
namespace {
using namespace desktop;
using namespace desktop::bluetooth_service;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

const bar::Entry *entry(const bar::State &state, const char *identifier) {
  for (const auto &menu : state.menus) {
    for (const auto &each : menu.entries) {
      if (each.identifier == identifier) {
        return &each;
      }
    }
  }
  return nullptr;
}

Picker::Found heard(uint8_t last, const char *name, int8_t rssi, uint16_t appearance,
                    bool connectable = true, bool hidService = false) {
  Picker::Found peer;
  peer.address = {0xc0, 0xde, 0x5c, 0, 0, last};
  peer.random = true;
  peer.name = name;
  peer.rssi = rssi;
  peer.appearance = appearance;
  peer.connectable = connectable;
  peer.hidService = hidService;
  return peer;
}
} // namespace

int main() {
  Picker picker;
  check(!picker.state().shown, "a machine without a controller has no Bluetooth icon");

  picker.controller = true;
  picker.up = true;
  auto state = picker.state();
  check(state.shown && state.popup == bar::Popup::Menus &&
            state.icon.picture == bar::Picture::Bluetooth && state.icon.value <= 0,
        "a controller with nothing connected shows a gray icon that opens the menu");
  check(state.menus.front().identifier == Picker::kDevices, "the icon opens the paired devices");
  check(state.tooltip == "No devices paired", "the tooltip says nothing is paired");
  check(entry(state, "pair-device") && entry(state, "pair-device")->enabled &&
            entry(state, "pair-device")->menu == Picker::kPair,
        "Pair a Device opens the pairing menu");

  picker.devices = {{"c0:de:5c:00:00:01", "MX Master 3S", true}};
  state = picker.state();
  check(state.icon.value > 0, "a connected device colors the icon");
  check(state.tooltip == "Connected to MX Master 3S", "the tooltip names the connected device");
  const auto *device = entry(state, "device-0");
  check(device && device->kind == bar::Entry::Kind::Menu && device->detail == "Connected" &&
            state.menu(device->menu),
        "a paired device opens a menu of its own");
  check(entry(state, "forget-0") && entry(state, "forget-0")->enabled &&
            !entry(state, "forget-0")->stays,
        "a device's menu forgets it, and closes");
  check(!entry(state, "device-battery"), "a device that does not say has no battery row");

  // A connected device's battery, beside it and in its menu; a disconnected one shows none.
  picker.devices.front().battery = 60;
  state = picker.state();
  check(state.tooltip == "Connected to MX Master 3S (60%)", "the tooltip gives the battery");
  check(entry(state, "device-0")->detail == "Connected, 60%" && entry(state, "device-battery") &&
            entry(state, "device-battery")->label == "Battery 60%",
        "a connected device's row and menu give its battery");
  picker.devices.front().connected = false;
  state = picker.state();
  check(entry(state, "device-0")->detail == "Not connected" && !entry(state, "device-battery"),
        "a disconnected device gives no battery");
  picker.devices.front() = {"c0:de:5c:00:00:01", "MX Master 3S", true};
  check(!entry(state, "connect-0") && !entry(state, "disconnect-0"),
        "a mouse, which connects by itself, has neither Connect nor Disconnect");

  // An audio device is connected to and disconnected from its menu, which stays to say what came
  // of it.
  Picker headphones;
  headphones.controller = true;
  headphones.up = true;
  headphones.devices = {{"c0:de:5c:00:00:05", "Headphones", true}};
  headphones.devices.front().audio = true;
  state = headphones.state();
  check(entry(state, "disconnect-0") && entry(state, "disconnect-0")->enabled &&
            entry(state, "disconnect-0")->stays && !entry(state, "connect-0"),
        "connected headphones can be disconnected");
  headphones.devices.front().connected = false;
  state = headphones.state();
  check(entry(state, "connect-0") && entry(state, "connect-0")->enabled &&
            entry(state, "connect-0")->stays && !entry(state, "disconnect-0"),
        "disconnected headphones can be connected to");
  headphones.busy = true;
  headphones.connecting = "c0:de:5c:00:00:05";
  state = headphones.state();
  check(entry(state, "device-state")->label == "Connecting…" && !entry(state, "connect-0")->enabled,
        "headphones being connected to say so");
  headphones.busy = false;
  headphones.connecting.clear();
  headphones.message = "Could not connect to Headphones";
  check(entry(headphones.state(), "device-message") &&
            entry(headphones.state(), "device-message")->label == headphones.message,
        "a connection that failed says so in the device's menu");

  // A scan's devices: those that cannot be served, say nothing of what they are, as a ceiling fan
  // with only a name, or are paired already are left out, and the rest are listed strongest first.
  picker.heard({heard(1, "MX Master 3S", -40, 0x03c2), heard(2, "Keyboard", -70, 0x03c1),
                heard(3, "Phone", -30, 0x0040), heard(4, "", -35, 0),
                heard(5, "Beacon", -50, 0, false), heard(6, "HID service", -60, 0, true, true),
                heard(7, "Pen\x01", -65, 0x03c7), heard(8, "Ceiling fan", -20, 0),
                heard(9, "Remote", -55, 0x0180, true, true)});
  check(picker.found.size() == 4 && picker.found[0].name == "Remote" &&
            picker.found[1].name == "HID service" && picker.found[2].name == "Pen\x01" &&
            picker.found[3].name == "Keyboard",
        "a scan offers connectable, named HID devices not yet paired, strongest first");
  // A Classic peer is offered when its class of device says audio, and a phone's does not.
  auto classic = [](uint8_t last, const char *name, uint32_t deviceClass) {
    auto peer = heard(last, name, -45, 0);
    peer.random = false;
    peer.deviceClass = deviceClass;
    return peer;
  };
  Picker audio;
  audio.heard({classic(1, "Headphones", 0x240418), classic(2, "Phone", 0x5a020c),
               classic(3, "Headset", 0x240404), classic(4, "Speaker", 0x240414)});
  check(audio.found.size() == 3 && Picker::kindOf(audio.found[0]) == "Headphones" &&
            Picker::kindOf(audio.found[1]) == "Headset" &&
            Picker::kindOf(audio.found[2]) == "Speaker",
        "a scan offers Classic audio devices, and says what each is");

  state = picker.state();
  check(entry(state, "pair-2") && entry(state, "pair-2")->label == "Pen" &&
            entry(state, "pair-2")->detail == "Pen, -65 dBm",
        "a device's name is shown without control characters, with what it is and its signal");
  check(entry(state, "pair-1")->detail == "Input device, -60 dBm" &&
            entry(state, "pair-0")->detail == "Input device, -55 dBm",
        "a device listing the HID service is an input device, whatever else its appearance says");
  check(entry(state, "pair-0")->enabled && entry(state, "rescan")->enabled,
        "the devices can be paired with and scanned for");

  picker.busy = true;
  picker.pairing = "Keyboard";
  state = picker.state();
  check(!entry(state, "pair-0")->enabled && !entry(state, "rescan")->enabled &&
            !entry(state, "toggle-bluetooth")->enabled,
        "nothing else can be done while pairing");
  check(entry(state, "pair-status")->label == "Pairing with Keyboard…",
        "the pairing menu says what it is pairing with");
  picker.busy = false;
  picker.pairing.clear();

  picker.scanning = true;
  state = picker.state();
  check(entry(state, "pair-status")->label == "Looking for devices…" &&
            !entry(state, "pair-0")->enabled,
        "a scan under way says so, and holds off pairing");
  picker.scanning = false;

  picker.off = true;
  state = picker.state();
  check(state.icon.picture == bar::Picture::BluetoothOff && state.tooltip == "Bluetooth is off",
        "Bluetooth off strikes through the icon");
  check(entry(state, "toggle-bluetooth")->label == "Turn Bluetooth On" &&
            !entry(state, "pair-device")->enabled && !entry(state, "pair-0")->enabled,
        "while off, Bluetooth can be turned on, but nothing paired");

  picker.off = false;
  picker.up = false;
  check(picker.state().tooltip == "Bluetooth is unavailable",
        "a controller that is not up says Bluetooth is unavailable");

  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("The bar's Bluetooth checks passed.\n");
  return 0;
}
