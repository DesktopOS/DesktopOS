/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows' controls as plain values
 *   Desktop Automation Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// A window's controls as library/automation/automation.capnp describes them, as plain values, which
// <automation/automation.h> reads them into. Apart from it, so code that only looks at a tree, as
// the Shell's keyboard hints do, builds and is tested on the build machine.
namespace desktop::automation {

// What kind of control a node is, in the schema's order.
enum class Role : uint8_t {
  Row,
  Column,
  Grid,
  Scroll,
  List,
  Table,
  Label,
  TextField,
  Button,
  Checkbox,
  RadioButton,
  Icon,
  ComboBox,
  ColorPicker,
  Slider,
  SpinBox,
  Menu,
  MenuItem,
  Separator,
  StatusBar,
  Tabs,
  Graph,
  Meter,
  Splitter,
};

// What can be asked of a node; see Automation.execute.
enum class Action : uint8_t { Focus, Activate, Increment, Decrement, Expand, Collapse };

// A check box's state, a radio button's or a marked menu item's, or None for anything else.
enum class Checked : uint8_t { None, Off, On, Mixed };

// The longest value a node reports, in bytes; a longer one is cut at a character's end.
inline constexpr size_t kMaximumValue = 4096;

// How many levels of a tree a read gives at most, which Controls::get takes for all of them.
inline constexpr uint32_t kEveryLevel = UINT32_MAX;

// A rectangle in the window's logical units, from its content's top left corner.
struct Area {
  float x = 0, y = 0, width = 0, height = 0;
  bool empty() const { return width <= 0 || height <= 0; }
  bool operator==(const Area &) const = default;
};

// One control and those inside it, as Automation.Node describes it.
struct Node {
  std::string path;
  Role role = Role::Label;
  std::string name, description, value;
  bool valueCut = false;
  std::vector<std::string> options;
  float minimum = 0, maximum = 0, current = 0;
  Checked checked = Checked::None;
  bool enabled = false, focusable = false, focused = false, pressed = false, expanded = false,
       secret = false, isDefault = false, settable = false;
  std::vector<Action> actions;
  Area bounds, shown;
  std::vector<Node> children;
  // How many children it has, which is more than `children` holds where a read left some out.
  uint32_t childCount = 0;

  bool operator==(const Node &) const = default;

  bool takes(Action action) const {
    for (auto each : actions) {
      if (each == action) {
        return true;
      }
    }
    return false;
  }
};
} // namespace desktop::automation
