/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Wi-Fi on the bar
 *   Desktop Wireless Service
 **********************************************************/
#pragma once
#include "policy.h"
#include <algorithm>
#include <bar/item.h>
#include <cstdint>
#include <string>
#include <vector>

// What the bar item the wireless service publishes as `bar.wireless` shows (library/bar/README.md):
// the icon and its tooltip, the menu of networks with the picker's own state, and the dialogs for
// joining. Kept apart from the service, which fills in the radios and acts on what is chosen, so it
// is tested on the build machine. See drivers/wireless.md#the-bar-item.
//
// The item holds names and readings, never saved keys. Network names stay byte strings; what the
// bar shows escapes the bytes its single-line ASCII controls cannot show.
namespace desktop::wireless_service {

class Picker {
public:
  // Wireless.Security's ordinals.
  static constexpr uint8_t kOpen = 0, kWep = 1, kWpa2 = 2, kWpa3 = 3, kEnterprise = 4;

  enum class State : uint8_t { Idle, Joining, Joined };

  struct Radio {
    std::string name;
    Ssid ssid;
    // Why it is not joined, as the bar says it, or empty.
    std::string failure;
    bool managed = false, paused = false, off = false;
    State state = State::Idle;
    int16_t signal = 0;
    uint16_t channel = 0;
    uint64_t bitsPerSecond = 0;
  };

  struct Network {
    Ssid ssid;
    uint8_t security = kOpen;
    int16_t signal = 0;
    bool hidden = false;
  };

  // What the service reports: each radio, the known networks, and whether Wi-Fi is off.
  std::vector<Radio> radios;
  std::vector<Network> known;
  bool off = false;

  // The picker's own: the radio it acts on, the networks its last scan heard, whether a scan or a
  // command is under way, and what the last one left to say.
  std::string selected;
  std::vector<Network> networks;
  std::string message;
  bool busy = false, scanning = false, scanned = false;

  // The forms' identifiers: joining a network a scan heard, which `joining` names, and joining one
  // by name.
  static constexpr const char *kJoin = "join";
  static constexpr const char *kOther = "other";
  Network joining;

  const Radio *radio() const {
    for (const auto &entry : radios) {
      if (entry.name == selected) {
        return &entry;
      }
    }
    return nullptr;
  }

  // Keeps the radio selected, or selects the first managed one, or the first.
  void reconcile() {
    if (!radio()) {
      auto found = std::ranges::find_if(radios, [](const Radio &each) { return each.managed; });
      selected = found != radios.end() ? found->name : radios.empty() ? "" : radios.front().name;
    }
  }

  bool available() const {
    const auto *r = radio();
    return r && r->managed && !r->off && !off;
  }

  static std::string name(const Ssid &bytes) {
    if (bytes.empty()) {
      return "Hidden network";
    }
    std::string text;
    const char hex[] = "0123456789abcdef";
    for (unsigned char c : bytes) {
      if (c >= 32 && c <= 126 && c != '\\') {
        text += static_cast<char>(c);
      } else if (c == '\\') {
        text += "\\\\";
      } else {
        text += "\\x";
        text += hex[c >> 4];
        text += hex[c & 15];
      }
    }
    return text;
  }

  static const char *securityName(uint8_t security) {
    switch (security) {
    case kOpen:
      return "Open";
    case kWpa2:
      return "WPA2";
    case kWep:
      return "WEP (unsupported)";
    case kWpa3:
      return "WPA3 (unsupported)";
    case kEnterprise:
      return "802.1X (unsupported)";
    default:
      return "Unsupported";
    }
  }

  static bool supported(uint8_t security) { return security == kOpen || security == kWpa2; }

  // An open network cannot use a protected one's saved identity.
  bool remembered(const Network &network) const {
    return std::ranges::any_of(known, [&](const Network &entry) {
      return entry.ssid == network.ssid && entry.security == network.security;
    });
  }

  std::string status() const {
    const auto *r = radio();
    if (off) {
      return "Wi-Fi is off";
    }
    if (!r) {
      return "No Wi-Fi radio";
    }
    if (!r->managed) {
      return "Radio is managed by another program";
    }
    if (r->off) {
      return "Wi-Fi is off at the hardware switch";
    }
    if (r->state == State::Joined) {
      return "Connected to " + name(r->ssid);
    }
    if (r->state == State::Joining) {
      return "Connecting to " + name(r->ssid);
    }
    if (!r->failure.empty()) {
      return r->failure;
    }
    return r->paused ? "Disconnected; automatic joining paused" : "Wi-Fi is not connected";
  }

  // A passphrase a WPA2 network can be joined with: 8 to 63 bytes, or the key as 64 hexadecimal
  // digits.
  static bool validKey(const std::string &key) {
    if (key.size() >= 8 && key.size() <= 63) {
      return true;
    }
    return key.size() == 64 && std::ranges::all_of(key, [](unsigned char c) {
             return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
           });
  }

  // The icon, gray while disconnected, with dots while connecting and a slash while Wi-Fi or the
  // kill switch holds it off; its tooltip; and the menu of networks with Saved Networks. Absent
  // without a radio.
  bar::State state() const {
    bar::State state;
    if (radios.empty()) {
      return state;
    }
    const auto *r = radio();
    auto joined = r && r->managed && r->state == State::Joined;
    state.shown = true;
    state.name = "Wi-Fi";
    state.icon.picture = off || (r && r->off)              ? bar::Picture::WirelessOff
                         : r && r->state == State::Joining ? bar::Picture::WirelessJoining
                                                           : bar::Picture::Wireless;
    state.icon.value = joined ? 1 : 0;
    state.tooltip = status();
    if (joined && !off && !r->off) {
      state.tooltip += "\nSignal: " + std::to_string(r->signal) + " dBm, channel " +
                       std::to_string(r->channel) +
                       "\nLink rate: " + std::to_string(r->bitsPerSecond / 1000000) + " Mb/s";
    }
    if (radios.size() > 1 && r) {
      state.tooltip += "\nRadio: " + r->name;
    }
    state.popup = bar::Popup::Menus;
    state.menus = {networksMenu(), savedMenu()};
    return state;
  }

  // The menu the icon opens, which scans as it is shown. Each row stays open, to show what it
  // started.
  static constexpr const char *kNetworks = "networks";
  bar::Menu networksMenu() const {
    bar::Menu menu{kNetworks, {}, kWidth, kRows};
    auto &rows = menu.entries;
    auto acting = available() && !busy && !scanning;
    rows.push_back(
        bar::Entry::action("toggle-wifi", off ? "Turn Wi-Fi On" : "Turn Wi-Fi Off", !busy));
    rows.push_back(bar::Entry::note("wifi-status", status()));
    if (!message.empty()) {
      rows.push_back(bar::Entry::note("wifi-message", message));
    }
    if (radios.size() > 1) {
      rows.push_back(bar::Entry::separator("radios"));
      for (const auto &each : radios) {
        rows.push_back(
            bar::Entry::action("radio-" + each.name, each.name, !busy && !scanning,
                               each.name == selected ? bar::Mark::Radio : bar::Mark::None));
      }
    }
    rows.push_back(bar::Entry::separator("networks"));
    if (scanning || !scanned) {
      rows.push_back(bar::Entry::note("scanning", scanning ? "Scanning…" : "Scan for networks"));
    } else if (networks.empty()) {
      rows.push_back(bar::Entry::note("empty", "No networks found"));
    }
    const auto *r = radio();
    for (size_t index = 0; index < networks.size(); ++index) {
      const auto &network = networks[index];
      auto connected = r && r->state == State::Joined && r->ssid == network.ssid;
      rows.push_back(
          bar::Entry::action("network-" + std::to_string(index),
                             name(network.ssid) + (remembered(network) ? " (saved)" : ""),
                             acting && !network.ssid.empty() && supported(network.security),
                             connected ? bar::Mark::Radio : bar::Mark::None,
                             std::string(securityName(network.security)) + ", " +
                                 std::to_string(network.signal) + " dBm"));
    }
    rows.push_back(bar::Entry::separator("wifi-actions"));
    rows.push_back(bar::Entry::action("rescan", "Scan Again", acting));
    rows.push_back(bar::Entry::action("other-network", "Other Network…", acting));
    rows.push_back(
        bar::Entry::opening("saved-networks", "Saved Networks…", "saved", !known.empty() && !busy));
    rows.push_back(bar::Entry::action("disconnect", "Disconnect",
                                      available() && !busy && r && r->state != State::Idle));
    for (auto &row : rows) {
      row.stays = true;
    }
    return menu;
  }

  // Each remembered network, including ones the scan did not hear, to join or forget.
  bar::Menu savedMenu() const {
    bar::Menu menu{"saved", {}, kWidth, 0};
    for (size_t index = 0; index < known.size(); ++index) {
      const auto &network = known[index];
      auto connect = bar::Entry::action("saved-" + std::to_string(index), name(network.ssid),
                                        available() && !busy, bar::Mark::None, "Connect");
      connect.stays = true;
      menu.entries.push_back(std::move(connect));
      auto forget = bar::Entry::action("forget-" + std::to_string(index),
                                       "Forget " + name(network.ssid), !busy);
      forget.stays = true;
      menu.entries.push_back(std::move(forget));
    }
    if (menu.entries.empty()) {
      menu.entries.push_back(bar::Entry::note("empty", "No saved networks"));
    }
    return menu;
  }

  // The dialog for a protected network a scan heard: its name and a masked password field.
  bar::Form joinForm(std::string failure = {}) const {
    bar::Form form{kJoin, "Connect to Wi-Fi", {}, "Connect", "Connecting…", std::move(failure)};
    form.fields.push_back(bar::Field::note("network-name", name(joining.ssid)));
    form.fields.push_back(bar::Field::textField("password", "Password", 8, 64, true));
    return form;
  }

  // The dialog for a network by name: up to 32 bytes of it, whether it is open, whether it hides
  // its name, which it is assumed to, and the password, which an open one has none of. `ssid`
  // keeps what was typed when a submission failed.
  bar::Form otherForm(std::string ssid = {}, bool open = false, bool hidden = true,
                      std::string failure = {}) const {
    bar::Form form{kOther, "Connect to Wi-Fi", {}, "Connect", "Connecting…", std::move(failure)};
    auto named = bar::Field::textField("network-name", "Network name", 1, 32);
    named.text = std::move(ssid);
    form.fields.push_back(std::move(named));
    form.fields.push_back(bar::Field::checkBox("open-network", "Open network", open));
    form.fields.push_back(bar::Field::checkBox("hidden-network", "Hidden network", hidden));
    auto password = bar::Field::textField("password", "Password", 8, 64, true);
    password.unless = "open-network";
    form.fields.push_back(std::move(password));
    return form;
  }

  // The menu's width and the rows it makes room for as a scan's networks arrive.
  static constexpr uint16_t kWidth = 420;
  static constexpr uint16_t kRows = 16;
};

} // namespace desktop::wireless_service
