/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Wi-Fi on the bar
 *   Desktop Wireless Service
 **********************************************************/
#include "item.h"

#include <cstdio>
#include <cstring>

// The bar's Wi-Fi on the build machine: its icon and tooltip, which rows of its menu are enabled,
// what its dialogs ask for, and how network names are shown.
namespace {
using namespace desktop;
using namespace desktop::wireless_service;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

Ssid named(const char *text) { return Ssid(text, text + strlen(text)); }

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
} // namespace

int main() {
  Picker picker;
  check(!picker.state().shown, "a machine without radios has no Wi-Fi icon");

  Picker::Radio radio;
  radio.name = "radio0";
  radio.ssid = named("Home");
  radio.managed = true;
  radio.state = Picker::State::Joined;
  radio.signal = -45;
  radio.channel = 36;
  radio.bitsPerSecond = 585000000;
  picker.radios = {radio};
  picker.reconcile();
  auto state = picker.state();
  check(state.shown && state.popup == bar::Popup::Menus && state.icon.value > 0 &&
            state.icon.picture == bar::Picture::Wireless,
        "a joined radio shows a connected icon that opens the picker");
  check(state.tooltip.find("Home") != std::string::npos &&
            state.tooltip.find("585 Mb/s") != std::string::npos,
        "the tooltip describes the joined network and link rate");
  check(entry(state, "scanning") && !entry(state, "scanning")->enabled,
        "before a scan the picker says it has none");

  picker.networks = {{named("Home"), Picker::kWpa2, -45},
                     {named("Future"), Picker::kWpa3, -50},
                     {{}, Picker::kOpen, -60}};
  picker.scanned = true;
  state = picker.state();
  check(entry(state, "network-0")->mark == bar::Mark::Radio && entry(state, "network-0")->enabled &&
            !entry(state, "network-1")->enabled && !entry(state, "network-2")->enabled,
        "the picker marks the connection and disables unsupported and unnamed networks");
  check(entry(state, "network-0")->detail == "WPA2, -45 dBm" && entry(state, "network-0")->stays,
        "a network's row gives its security and signal, and stays open");
  check(!entry(state, "saved-networks")->enabled &&
            entry(state, "saved-networks")->kind == bar::Entry::Kind::Menu,
        "Saved Networks opens a menu of its own, once there are any");

  picker.off = true;
  state = picker.state();
  check(state.icon.picture == bar::Picture::WirelessOff && !entry(state, "network-0")->enabled &&
            !entry(state, "rescan")->enabled &&
            entry(state, "toggle-wifi")->label == "Turn Wi-Fi On",
        "Wi-Fi off disables scanning and joining");
  picker.off = false;

  picker.busy = true;
  check(!entry(picker.state(), "toggle-wifi")->enabled, "a command under way disables the rest");
  picker.busy = false;

  picker.known = {{named("Home"), Picker::kWpa2}};
  state = picker.state();
  check(entry(state, "saved-networks")->enabled && entry(state, "saved-0") &&
            entry(state, "forget-0")->label == "Forget Home",
        "saved networks can be joined or forgotten");
  check(picker.remembered({named("Home"), Picker::kWpa2}) &&
            !picker.remembered({named("Home"), Picker::kOpen}),
        "an open network cannot use a protected network's saved identity");

  check(!Picker::validKey("short"), "a short WPA2 password cannot join");
  check(Picker::validKey("long enough"), "a WPA2 password can join");
  check(!Picker::validKey(std::string(64, 'z')), "64 bytes must be a hexadecimal key");
  check(Picker::validKey(std::string(64, 'a')), "64 hexadecimal digits can join");

  picker.joining = {named("Cafe"), Picker::kWpa2, -50};
  auto join = picker.joinForm("Incorrect password");
  check(join.identifier == Picker::kJoin && join.fields.size() == 2 &&
            join.fields[0].label == "Cafe" && join.fields[1].secret &&
            join.fields[1].minimum == 8 && join.fields[1].maximum == 64 &&
            join.message == "Incorrect password",
        "joining a protected network asks for its password, saying why the last try failed");
  auto other = picker.otherForm("Hidden", true, false);
  check(other.identifier == Picker::kOther && other.fields[0].text == "Hidden" &&
            other.fields[0].maximum == 32 && other.fields[1].check && !other.fields[2].check &&
            other.fields[3].unless == "open-network" && other.fields[3].text.empty(),
        "joining by name keeps what was typed but the password, which an open network skips");

  check(Picker::name(Ssid{'a', 0, 'b'}) == "a\\x00b", "binary network names are escaped");
  check(Picker::name({}) == "Hidden network", "an unnamed network is called hidden");

  if (failures) {
    printf("%d check(s) failed.\n", failures);
    return 1;
  }
  printf("The bar's Wi-Fi passed.\n");
  return 0;
}
