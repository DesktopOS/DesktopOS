/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a control is, as plain values
 *   Desktop Description Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The words the desktop describes controls in: what each is, what it holds, the state it is in and
// what can be asked of it. The toolkit describes its own controls in them (ui::Control::semantics),
// automation carries them to other programs, and a command describes its output in them for the
// Terminal to draw. library/description/description.capnp is the same words in messages, and these
// are plain values, which <description/wire.h> reads and writes; code that only looks at them
// builds and is tested on the build machine. See library/description/README.md.
namespace desktop::description {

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

// What can be asked of a control: to take keyboard focus, to be activated as a press, Space or
// Enter would, to move a step either way, as a slider, a spin box, a table's selection and a scroll
// region do, or to open or close a combo box's list, a color picker's panel, or in an outline, the
// rows beneath a table's selected row.
enum class Action : uint8_t { Focus, Activate, Increment, Decrement, Expand, Collapse };

// A check box's state, whether a radio button is the one selected, or whether a menu item has its
// mark; None for anything else.
enum class Checked : uint8_t { None, Off, On, Mixed };

// Whether the rows beneath a row of an outline are hidden or shown; None for one with none.
enum class Disclosure : uint8_t { None, Closed, Open };

// What the picture before a row's first cell is of.
enum class Picture : uint8_t { None, Folder, File };

// The longest value of a control or cell of a table a message carries, in bytes; a longer one is
// cut at a character's end.
inline constexpr size_t kMaximumValue = 4096;

// A rectangle in the window's logical units, from its content's top left corner.
struct Area {
  float x = 0, y = 0, width = 0, height = 0;
  bool empty() const { return width <= 0 || height <= 0; }
  bool operator==(const Area &) const = default;
};

// A table's column: its title, and how its cells are shown. `key` names it among the table's.
struct Column {
  std::string key;
  std::string title;

  // Its cells line up at their end, as sizes do.
  bool alignEnd = false;

  // Its cells are numbers or dates, which sort largest or latest first to begin with.
  bool numeric = false;

  // Its cells are shares of a whole, from 0 to 1 in Row::values, to be drawn as meters.
  bool meter = false;

  bool operator==(const Column &) const = default;
};

// Which column a table is sorted by, if any, and which way.
struct Order {
  std::string column;
  bool descending = false;
  bool operator==(const Order &) const = default;
};

struct Row {
  // Its cells' text, one for each column.
  std::vector<std::string> cells;

  // What its cells come to where they are numbers, for sorting and for meters: none, or one for
  // each column, empty for a cell that is only its text.
  std::vector<std::optional<double>> values;

  // What the row is, such as a file's path or a process's ID, which a command takes; or empty.
  std::string identity;

  Picture picture = Picture::None;

  // In an outline, how many rows it is beneath, and whether those beneath it are shown.
  unsigned depth = 0;
  Disclosure disclosure = Disclosure::None;

  bool selected = false;

  bool operator==(const Row &) const = default;
};

// Something to do with a row of a command's output: `title` on a button, which types `command` and
// the row's identity at the prompt. `path` is that the identity is a file's path, which is taken
// from the directory the output was written in.
struct Command {
  std::string title;
  std::string command;
  bool path = false;
  bool operator==(const Command &) const = default;
};

// A table: its columns, how many rows it has, and those of them that were asked for, from `first`
// on. `sorts` is whether it can be sorted by another of its columns.
struct Table {
  std::vector<Column> columns;
  Order order;
  uint64_t count = 0;
  uint64_t first = 0;
  std::vector<Row> rows;
  std::vector<Command> commands;
  bool sorts = false;
  bool operator==(const Table &) const = default;
};

// Text of many lines: how many it has, and those of them that were asked for, from `first` on,
// without their line breaks.
struct Lines {
  uint64_t count = 0;
  uint64_t first = 0;
  std::vector<std::string> lines;
  bool operator==(const Lines &) const = default;
};

// A picture: its size in pixels, and a number that stays the same while the picture does.
struct Image {
  uint64_t identity = 0;
  uint32_t width = 0, height = 0;
  bool operator==(const Image &) const = default;
};

// An image's pixels, at the size `image` says: red, green and blue in sRGB, a byte each, row after
// row from the top.
struct Pixels {
  Image image;
  std::vector<uint8_t> bytes;
};

// What a control is, apart from where it is and what is inside it.
struct Control {
  Role role = Role::Label;

  // What it is called: its text, or what an icon or slider describes itself as.
  std::string name;

  // More about it: its tooltip.
  std::string description;

  // What it holds, as text: a field's value, with an asterisk for each character when secret, a
  // combo box's choice, a slider's or spin box's number, a color picker's color, the first cell of
  // a table's selected row, or a battery's reading.
  std::string value;

  // A combo box's choices.
  std::vector<std::string> options;

  // A slider's or spin box's range and value, a table's rows and the selected one, or how far a
  // scroll region can scroll and has.
  float minimum = 0, maximum = 0, current = 0;

  Checked checked = Checked::None;

  bool enabled = false;   // It takes input.
  bool focusable = false; // Tab or a press can focus it.
  bool focused = false;   // It has keyboard focus, which the window may not.
  bool pressed = false;   // A press or Space is holding it.
  bool expanded = false;  // Its list or panel is open.
  bool secret = false;    // Its value is masked.
  bool isDefault = false; // Enter presses it when focus is on something Enter does not press.
  bool settable = false;  // It can be given a value.
  bool heading = false;   // It is a label that names what follows it.

  std::vector<Action> actions;

  // A table's columns and order. A window gives its rows apart from it, since it may have many
  // thousands: see automation::Controls::rows.
  std::optional<Table> table;

  // How many lines a control for text of many lines has, such as an editor, which a window gives
  // apart from it too, and the picture a control shows, whose pixels it does: see
  // automation::Controls::lines and image.
  std::optional<Lines> lines;
  std::optional<Image> image;

  bool operator==(const Control &) const = default;

  bool takes(Action action) const {
    for (auto each : actions) {
      if (each == action) {
        return true;
      }
    }
    return false;
  }
};

// One control of a window, where it is, and those inside it.
struct Node : Control {
  // The keys from the window's root to it, joined with slashes.
  std::string path;

  // Whether `value` was cut to kMaximumValue.
  bool valueCut = false;

  // Where it is, and the part of that in view: inside every scroll region and container around it,
  // and empty when none of it shows.
  Area bounds, shown;

  std::vector<Node> children;

  // How many children it has, which is more than `children` holds where a read left some out.
  uint32_t childCount = 0;

  bool operator==(const Node &) const = default;
};
} // namespace desktop::description
