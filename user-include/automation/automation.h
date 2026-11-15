/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reaching windows' controls from outside them
 *   Desktop Automation Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The client side of library/automation/automation.capnp and of Compositor.windows and automate
// in services/compositor/window.capnp: listing the windows, opening a channel to one's controls,
// and reading, setting and activating them, for a program given `windows:automate`. Plain values
// mirror the schema's, so callers need not include it. Built as libautomation.so, which carries
// the schema's code for the toolkit that serves it too. See library/automation/README.md.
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

  bool takes(Action action) const {
    for (auto each : actions) {
      if (each == action) {
        return true;
      }
    }
    return false;
  }
};

// What kind of window the compositor lists, in the schema's order.
enum class Kind : uint8_t { Window, Dialog, Panel, Popup, Menu, Hud, Overlay };

// A window as Compositor.windows lists it.
struct Window {
  uint32_t identifier = 0;
  Kind kind = Kind::Window;
  uint32_t owner = 0;
  std::string application, title;
  bool automatable = false, focused = false, current = false, shown = false;
};

// The words hey and the README use: "textField", "activate", "on", "dialog", as the schema spells
// them. actionNamed reads one back.
Export std::string_view nameOf(Role role);
Export std::string_view nameOf(Action action);
Export std::string_view nameOf(Checked checked);
Export std::string_view nameOf(Kind kind);
Export std::optional<Action> actionNamed(std::string_view name);

// The node `path` names under `root`, as the window itself finds one: the node whose path it is,
// or else the first, in declaration order, whose path ends with it after a slash. An empty path is
// the root. Null for none.
Export const Node *find(const Node &root, std::string_view path);

// The window `name` names: its identifier in decimal; or else among those whose application or
// title is `name`, ignoring case, the current one, the focused one, and then the first that offers
// its controls, a window before a dialog, popup or HUD surface. Null for none.
Export const Window *findWindow(const std::vector<Window> &windows, std::string_view name);

// The compositor's list of windows and the channels to their controls. Belongs to the executor's
// thread; stop it, drain the executor, and then destroy it.
class Export Desktop {
public:
  explicit Desktop(base::Executor &executor);
  ~Desktop();
  Desktop(const Desktop &) = delete;
  Desktop &operator=(const Desktop &) = delete;

  // Opens the compositor's service. False if it could not be opened.
  base::Async<bool> open();

  // The windows, at once when `since` differs from the list's generation, and otherwise once the
  // list changes, with the generation in `generation`. kAccessDenied without `windows:automate`.
  base::Async<SystemCallError> windows(std::vector<Window> &into, uint32_t since = 0,
                                       uint32_t *generation = nullptr);

  // A channel to a window's controls, for Controls. kNotFound for a window not listed, kNoCall for
  // one that does not offer its controls, kBusy while too many wait for it to take theirs.
  base::Async<SystemCallError> automate(uint32_t window, base::Channel &into);

  void stop();

private:
  struct State;
  base::Executor &executor_;
  std::unique_ptr<State> state_;
};

// One window's controls, over a channel from Desktop::automate. Each call's error is the window's:
// kNotFound for no node at the path, kNotReady for a disabled one, kNoCall for something it does
// not do and kInvalid for a value it does not take; kPeerClosed once the window has gone. Belongs
// to the executor's thread, as Desktop does.
class Export Controls {
public:
  Controls(base::Executor &executor, base::Channel channel);
  ~Controls();
  Controls(const Controls &) = delete;
  Controls &operator=(const Controls &) = delete;

  // The node at `path`, the root for an empty one, and `depth` levels of those inside it. What one
  // answer left out is read again by path, until the tree is whole or the controls changed between
  // two reads, which starts it over, at most a few times. `generation` is the window's as of the
  // read.
  base::Async<SystemCallError> get(std::string_view path, Node &into, uint32_t depth = kEveryLevel,
                                   uint64_t *generation = nullptr);

  // Automation.set and execute, with the generation once the window has rebuilt after them.
  base::Async<SystemCallError> set(std::string_view path, std::string_view value,
                                   uint64_t *generation = nullptr);
  base::Async<SystemCallError> execute(std::string_view path, Action action,
                                       uint64_t *generation = nullptr);

  // The generation once it differs from `since`, and once no work an action started is under way.
  base::Async<SystemCallError> changed(uint64_t since, uint64_t &generation);
  base::Async<SystemCallError> settle(uint64_t *generation = nullptr);

  void stop();

private:
  struct State;
  base::Async<SystemCallError> fetch(std::string path, Node &into, uint32_t depth,
                                     uint64_t &generation);
  std::unique_ptr<State> state_;
};
} // namespace desktop::automation
