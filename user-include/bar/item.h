/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bar items
 *   Desktop Bar Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window/status.h>

// What a bar item shows, as a service publishes it and the Shell draws it: the BarItem interface's
// structures (library/bar/baritem.capnp) as plain values, which <bar/wire.h> converts. Nothing here
// needs the encoding, so a service's description of its item can be tested on the build machine.
// See library/bar/README.md.
namespace desktop::bar {

// The prefix of the service names items are served under.
inline constexpr const char *kServicePrefix = "bar.";

// The most pixels a side of a picture an application gives its item, which is enough for the bar on
// a display of any scale and leaves room in a message for its menus.
inline constexpr uint32_t kMaximumPicture = 48;

enum class Picture : uint8_t {
  None,
  Battery,
  Brightness,
  Volume,
  VolumeMuted,
  Wireless,
  WirelessOff,
  WirelessJoining,
  Power,
  Bluetooth,
  BluetoothOff,
  Processor,
  Memory,
  Gpu,
  Camera,
  Microphone,
  MicrophoneMuted
};
enum class Supply : uint8_t { Battery, Charging, Mains };
enum class Mark : uint8_t { None, Check, Radio };

struct Icon {
  Picture picture = Picture::None;
  // A picture of a compiled set in /Desktop/Icons in place of `picture`.
  std::string set;
  std::string name;
  float value = 0;
  Supply supply = Supply::Battery;

  // A graph of `history` beside the picture, each reading from 0 to 1, oldest first; see
  // BarItem.Icon.
  bool graphed = false;
  std::vector<float> history;

  // An application's own picture, `side` pixels square and at most kMaximumPicture; see
  // BarItem.Icon.
  uint32_t side = 0;
  std::vector<uint8_t> pixels;

  bool operator==(const Icon &) const = default;
};

struct Entry {
  enum class Kind : uint8_t { Action, Separator, Menu, Copy, Link };

  Kind kind = Kind::Action;
  std::string identifier;
  std::string label;
  std::string detail;
  bool enabled = true;
  Mark mark = Mark::None;
  bool stays = false;
  // The menu a Kind::Menu entry shows.
  std::string menu;
  // What a Kind::Copy entry puts on the clipboard, or the URL a Kind::Link entry opens, which the
  // Shell does without calling activate.
  std::string value;

  bool operator==(const Entry &) const = default;

  static Entry action(std::string identifier, std::string label, bool enabled = true,
                      Mark mark = Mark::None, std::string detail = {}) {
    return {Kind::Action, std::move(identifier), std::move(label), std::move(detail), enabled,
            mark};
  }
  static Entry separator(std::string identifier) {
    Entry entry;
    entry.kind = Kind::Separator;
    entry.identifier = std::move(identifier);
    return entry;
  }
  // A row that only says something, as a status line does.
  static Entry note(std::string identifier, std::string label) {
    return action(std::move(identifier), std::move(label), false);
  }
  static Entry opening(std::string identifier, std::string label, std::string menu,
                       bool enabled = true) {
    Entry entry = action(std::move(identifier), std::move(label), enabled);
    entry.kind = Kind::Menu;
    entry.menu = std::move(menu);
    return entry;
  }
  static Entry copying(std::string identifier, std::string label, std::string text,
                       std::string detail = {}) {
    Entry entry =
        action(std::move(identifier), std::move(label), true, Mark::None, std::move(detail));
    entry.kind = Kind::Copy;
    entry.value = std::move(text);
    return entry;
  }
  static Entry linking(std::string identifier, std::string label, std::string url) {
    Entry entry = action(std::move(identifier), std::move(label));
    entry.kind = Kind::Link;
    entry.value = std::move(url);
    return entry;
  }
};

// A popup's size is fixed as it opens, so a menu that grows while open asks for room: at least
// `width` units and `rows` rows. Zero fits its entries as they are.
struct Menu {
  std::string identifier;
  std::vector<Entry> entries;
  uint16_t width = 0;
  uint16_t rows = 0;

  bool operator==(const Menu &) const = default;
};

struct Toggle {
  std::string identifier;
  std::string label;
  bool on = false;
  bool enabled = true;

  bool operator==(const Toggle &) const = default;
};

// One of a level's choices, a radio button below its toggles.
struct Choice {
  std::string identifier;
  std::string label;
  bool enabled = true;

  bool operator==(const Choice &) const = default;
};

struct Level {
  std::string name;
  double value = 0;
  double minimum = 0;
  double maximum = 100;
  double step = 1;
  double page = 10;
  std::string unit;
  std::vector<Toggle> toggles;
  // Radio buttons below the toggles, headed `choicesName`, of which `chosen` is selected.
  std::string choicesName;
  std::vector<Choice> choices;
  std::string chosen;

  bool operator==(const Level &) const = default;
};

struct Notice {
  float meter = 0;
  std::string text;

  bool operator==(const Notice &) const = default;
};

// What pressing an item's icon does: nothing, activate with no entry, open its first menu, or open
// its level's slider.
enum class Popup : uint8_t { None, Action, Menus, Level };

struct State {
  bool shown = false;
  std::string name;
  Icon icon;
  std::string tooltip;
  Popup popup = Popup::None;
  // With Popup::Menus, the first opens on a press.
  std::vector<Menu> menus;
  // With Popup::Level.
  Level level;
  Notice notice;
  uint32_t announced = 0;
  // What the item's program is doing; see BarItem.State.
  window::Status status;

  bool operator==(const State &) const = default;

  const Menu *menu(const std::string &identifier) const {
    for (const auto &each : menus) {
      if (each.identifier == identifier) {
        return &each;
      }
    }
    return nullptr;
  }
};

struct Field {
  enum class Kind : uint8_t { Note, Text, Check };

  Kind kind = Kind::Note;
  std::string identifier;
  std::string label;
  // A check box that disables this field while it is on.
  std::string unless;
  // Kind::Text.
  std::string text;
  bool secret = false;
  uint32_t minimum = 0;
  uint32_t maximum = 256;
  // Kind::Check.
  bool check = false;

  bool operator==(const Field &) const = default;

  static Field note(std::string identifier, std::string label) {
    Field field;
    field.identifier = std::move(identifier);
    field.label = std::move(label);
    return field;
  }
  static Field textField(std::string identifier, std::string label, uint32_t minimum,
                         uint32_t maximum, bool secret = false) {
    Field field;
    field.kind = Kind::Text;
    field.identifier = std::move(identifier);
    field.label = std::move(label);
    field.minimum = minimum;
    field.maximum = maximum;
    field.secret = secret;
    return field;
  }
  static Field checkBox(std::string identifier, std::string label, bool on) {
    Field field;
    field.kind = Kind::Check;
    field.identifier = std::move(identifier);
    field.label = std::move(label);
    field.check = on;
    return field;
  }
};

struct Form {
  std::string identifier;
  std::string title;
  std::vector<Field> fields;
  std::string submit;
  std::string busy;
  std::string message;

  bool operator==(const Form &) const = default;

  // No dialog: what an action that shows none answers.
  bool empty() const { return identifier.empty(); }
};

struct Value {
  std::string identifier;
  bool isText = true;
  std::string text;
  bool check = false;

  bool operator==(const Value &) const = default;
};

// The value a submission gave the field `identifier`, or null.
inline const Value *valueOf(const std::vector<Value> &values, std::string_view identifier) {
  for (const auto &value : values) {
    if (value.identifier == identifier) {
      return &value;
    }
  }
  return nullptr;
}

} // namespace desktop::bar
