#pragma once
#include <ui/controls.h>

namespace desktop::shell {

// Shell declarations hold names and readings, never saved keys. SSIDs remain byte strings for RPC;
// their displayed form escapes bytes the single-line ASCII controls cannot show.
class WirelessModel {
public:
  enum class Security { Open, Wpa2, Wep, Wpa3, Enterprise };
  enum class State { Idle, Joining, Joined };
  struct Network {
    std::string ssid;
    Security security = Security::Open;
    int16_t signal = 0;
    bool hidden = false;
  };
  struct Radio {
    std::string name, ssid, failure;
    bool managed = false, paused = false, off = false;
    State state = State::Idle;
    int16_t signal = 0;
    uint16_t channel = 0;
    uint64_t bitsPerSecond = 0;
  };

  ui::Lifetime lifetime;
  std::vector<Radio> radios;
  std::vector<Network> networks, known;
  std::string selected, message;
  bool off = false, busy = false, scanning = false, scanned = false;
  std::function<void()> open, toggle, scan, leave, saved, other, dismiss, submit;
  std::function<void(std::string)> selectRadio, forget;
  std::function<void(Network)> choose;

  // Draft fields for the current join dialog. The host releases their editing history on close.
  ui::State<std::string> ssid{""}, password{""};
  ui::State<bool> unprotected{false}, hidden{false};
  Network joining;
  bool manual = false;

  const Radio *radio() const {
    for (const auto &entry : radios) {
      if (entry.name == selected) {
        return &entry;
      }
    }
    return nullptr;
  }
  void reconcile() {
    if (!radio()) {
      auto found =
          std::find_if(radios.begin(), radios.end(), [](const auto &r) { return r.managed; });
      selected = found != radios.end() ? found->name : radios.empty() ? "" : radios.front().name;
    }
  }
  bool available() const {
    auto *r = radio();
    return r && r->managed && !r->off && !off;
  }
  static std::string name(std::string_view bytes) {
    if (bytes.empty()) {
      return "Hidden network";
    }
    std::string text;
    const char hex[] = "0123456789abcdef";
    for (unsigned char c : bytes) {
      if (c >= 32 && c <= 126 && c != '\\') {
        text += c;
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
  static const char *securityName(Security security) {
    switch (security) {
    case Security::Open:
      return "Open";
    case Security::Wpa2:
      return "WPA2";
    case Security::Wep:
      return "WEP (unsupported)";
    case Security::Wpa3:
      return "WPA3 (unsupported)";
    case Security::Enterprise:
      return "802.1X (unsupported)";
    }
    return "Unsupported";
  }
  static bool supported(Security security) {
    return security == Security::Open || security == Security::Wpa2;
  }
  bool remembered(const Network &network) const {
    return std::any_of(known.begin(), known.end(), [&](const auto &entry) {
      return entry.ssid == network.ssid && entry.security == network.security;
    });
  }
  std::string status() const {
    auto *r = radio();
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
  ui::Element icon() {
    auto *r = radio();
    auto glyph = off || (r && r->off)              ? ui::Icon::WirelessOff
                 : r && r->state == State::Joining ? ui::Icon::WirelessJoining
                                                   : ui::Icon::Wireless;
    auto element = ui::icon("wireless", glyph, "Wi-Fi", {lifetime.token(), open},
                            r && r->managed && r->state == State::Joined ? 1 : 0);
    element.tooltip = status();
    if (r && r->managed && r->state == State::Joined && !off && !r->off) {
      element.tooltip += "\nSignal: " + std::to_string(r->signal) + " dBm, channel " +
                         std::to_string(r->channel) +
                         "\nLink rate: " + std::to_string(r->bitsPerSecond / 1000000) + " Mb/s";
    }
    if (radios.size() > 1 && r) {
      element.tooltip += "\nRadio: " + r->name;
    }
    return element;
  }
  ui::Element menuView() {
    std::vector<ui::Element> rows;
    rows.push_back(ui::menuItem("toggle-wifi", off ? "Turn Wi-Fi On" : "Turn Wi-Fi Off",
                                {lifetime.token(), toggle}, !busy));
    rows.push_back(ui::menuItem("wifi-status", status(), {}, false));
    if (!message.empty()) {
      rows.push_back(ui::menuItem("wifi-message", message, {}, false));
    }
    if (radios.size() > 1) {
      rows.push_back(ui::separator("radios"));
      for (const auto &r : radios) {
        rows.push_back(ui::menuItem("radio-" + r.name, r.name,
                                    {lifetime.token(),
                                     [this, name = r.name] {
                                       if (selectRadio) {
                                         selectRadio(name);
                                       }
                                     }},
                                    !busy && !scanning,
                                    r.name == selected ? ui::MenuMark::Radio : ui::MenuMark::None));
      }
    }
    rows.push_back(ui::separator("networks"));
    if (scanning || !scanned) {
      rows.push_back(
          ui::menuItem("scanning", scanning ? "Scanning…" : "Scan for networks", {}, false));
    } else if (networks.empty()) {
      rows.push_back(ui::menuItem("empty", "No networks found", {}, false));
    }
    auto *r = radio();
    for (size_t i = 0; i < networks.size(); ++i) {
      auto network = networks[i];
      auto connected = r && r->state == State::Joined && r->ssid == network.ssid;
      auto text = name(network.ssid) + (remembered(network) ? " (saved)" : "");
      rows.push_back(ui::menuItem("network-" + std::to_string(i), std::move(text),
                                  {lifetime.token(),
                                   [this, network] {
                                     if (choose) {
                                       choose(network);
                                     }
                                   }},
                                  available() && !busy && !scanning && !network.ssid.empty() &&
                                      supported(network.security),
                                  connected ? ui::MenuMark::Radio : ui::MenuMark::None,
                                  std::string(securityName(network.security)) + ", " +
                                      std::to_string(network.signal) + " dBm"));
    }
    rows.push_back(ui::separator("wifi-actions"));
    rows.push_back(ui::menuItem("rescan", "Scan Again", {lifetime.token(), scan},
                                available() && !busy && !scanning));
    rows.push_back(ui::menuItem("other-network", "Other Network…", {lifetime.token(), other},
                                available() && !busy && !scanning));
    rows.push_back(ui::menuItem("saved-networks", "Saved Networks…", {lifetime.token(), saved},
                                !known.empty() && !busy));
    rows.push_back(ui::menuItem("disconnect", "Disconnect", {lifetime.token(), leave},
                                available() && !busy && r && r->state != State::Idle));
    return ui::menu("wireless-picker", std::move(rows), {lifetime.token(), dismiss});
  }
  ui::Element savedView() {
    std::vector<ui::Element> rows;
    for (size_t i = 0; i < known.size(); ++i) {
      auto network = known[i];
      rows.push_back(ui::menuItem("saved-" + std::to_string(i), name(network.ssid),
                                  {lifetime.token(),
                                   [this, network] {
                                     if (choose) {
                                       choose(network);
                                     }
                                   }},
                                  available() && !busy, ui::MenuMark::None, "Connect"));
      rows.push_back(ui::menuItem("forget-" + std::to_string(i), "Forget " + name(network.ssid),
                                  {lifetime.token(),
                                   [this, ssid = network.ssid] {
                                     if (forget) {
                                       forget(ssid);
                                     }
                                   }},
                                  !busy));
    }
    if (rows.empty()) {
      rows.push_back(ui::menuItem("empty", "No saved networks", {}, false));
    }
    return ui::menu("saved-wireless", std::move(rows), {lifetime.token(), dismiss});
  }
  bool validJoin() const {
    auto network = manual ? ssid.get() : joining.ssid;
    if (network.empty() || network.size() > 32 || !available() || busy) {
      return false;
    }
    if (manual ? unprotected.get() : joining.security == Security::Open) {
      return true;
    }
    auto &key = password.get();
    if (key.size() >= 8 && key.size() <= 63) {
      return true;
    }
    return key.size() == 64 && std::all_of(key.begin(), key.end(), [](unsigned char c) {
             return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
           });
  }
  ui::Element joinView() {
    std::vector<ui::Element> rows;
    if (manual) {
      auto field = ui::field("network-name", "Network name", ssid.bind());
      field.maxLength = 32;
      field.enabled = !busy;
      rows.push_back(std::move(field));
      auto open = ui::checkbox("open-network", "Open network", unprotected.bind());
      open.enabled = !busy;
      rows.push_back(std::move(open));
      auto concealed = ui::checkbox("hidden-network", "Hidden network", hidden.bind());
      concealed.enabled = !busy;
      rows.push_back(std::move(concealed));
    } else {
      rows.push_back(ui::label("network-name", name(joining.ssid)));
    }
    auto field = ui::field("password", "Password", password.bind());
    field.maxLength = 64;
    field.secret = true;
    field.enabled = !busy && !(manual ? unprotected.get() : joining.security == Security::Open);
    rows.push_back(std::move(field));
    rows.push_back(ui::label("join-status", busy ? "Connecting…" : message));
    rows.push_back(
        ui::row("buttons",
                {ui::spacer("before"),
                 ui::defaultButton("connect", "Connect", {lifetime.token(), submit}, validJoin()),
                 ui::button("cancel", "Cancel", {lifetime.token(), dismiss})}));
    return ui::column("join-wireless", std::move(rows));
  }
  static constexpr float kWidth = 420;
  static constexpr float joinHeight(bool manual) { return manual ? 200 : 130; }
};
} // namespace desktop::shell
