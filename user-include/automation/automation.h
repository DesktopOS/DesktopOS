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
#include <description/node.h>
#include <desktop/export.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The client side of library/automation/automation.capnp and of Compositor.windows and automate
// in services/compositor/window.capnp: listing the windows, opening a channel to one's controls,
// and reading, setting and activating them, for a program given `windows:automate`. The controls
// are plain values of <description/node.h>, so callers need not include the schema. Built as
// libautomation.so, which carries the schema's code for the toolkit that serves it too. See
// library/automation/README.md.
namespace desktop::automation {

// How many levels of a tree a read gives at most, which Controls::get takes for all of them.
inline constexpr uint32_t kEveryLevel = UINT32_MAX;

// The most pixels across or down an image is read at.
inline constexpr uint32_t kLargestImage = 1024;

// What kind of window the compositor lists, in the schema's order.
enum class Kind : uint8_t { Window, Dialog, Panel, Popup, Menu, Hud, Overlay };

// A window as Compositor.windows lists it.
struct Window {
  uint32_t identifier = 0;
  Kind kind = Kind::Window;
  uint32_t owner = 0;
  std::string application, title;
  bool automatable = false, focused = false, current = false, shown = false;

  // The workspace holding it, or zero for none, and whether that is the one lent to this program.
  uint32_t workspace = 0;
  bool aside = false;
};

// A workspace as Compositor.workspaces lists it: its identifier, its name, and whether it is the
// one a person is working in.
struct Workspace {
  uint32_t identifier = 0;
  std::string name;
  bool current = false;
};

// The word hey and the README use, as the schema spells it: "dialog".
Export std::string_view nameOf(Kind kind);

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

  // Opens the compositor's service. kAccessDenied for a program that was not given it.
  base::Async<SystemCallError> open();

  // The windows, at once when `since` differs from the list's generation, and otherwise once the
  // list changes, with the generation in `generation`. kAccessDenied without `windows:automate`.
  base::Async<SystemCallError> windows(std::vector<Window> &into, uint32_t since = 0,
                                       uint32_t *generation = nullptr);

  // A channel to a window's controls, for Controls. kNotFound for a window not listed, kNoCall for
  // one that does not offer its controls, kBusy while too many wait for it to take theirs.
  base::Async<SystemCallError> automate(uint32_t window, base::Channel &into);

  // Highlights an area of a window's content in its logical units, as Compositor.highlight does,
  // rounded out to whole units; an empty area takes the highlight away. kNotFound for a window not
  // listed.
  base::Async<SystemCallError> highlight(uint32_t window, description::Area area);

  // The workspaces in order, as windows() gives the windows.
  base::Async<SystemCallError> workspaces(std::vector<Workspace> &into, uint32_t since = 0,
                                          uint32_t *generation = nullptr);

  // For a program that shows a person a window itself, through its controls, while the window is
  // off screen: Compositor.lendWorkspace, useWindow, setAside, showWindow and closeWindow.
  base::Async<SystemCallError> lendWorkspace(std::string name);
  base::Async<SystemCallError> use(uint32_t window);
  base::Async<SystemCallError> setAside(uint32_t window, bool aside);
  base::Async<SystemCallError> show(uint32_t window);
  base::Async<SystemCallError> close(uint32_t window);

  // Stops it, closing the connection and failing the calls waiting on it. It may be destroyed once
  // finished(), or once its executor has drained.
  void stop();
  bool finished() const;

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

  // The node at `path`, the root for an empty one, and `depth` levels of those inside it, over as
  // many answers as they take. A change to the controls between two starts it over, at most a few
  // times. `generation` is the window's as of the read.
  base::Async<SystemCallError> get(std::string_view path, description::Node &into,
                                   uint32_t depth = kEveryLevel, uint64_t *generation = nullptr);

  // A table's columns, order and rows from `first` on, at most `count` of them, however many
  // answers they take. As with get, a change between two starts it over, at most a few times.
  // kNoCall for a control without rows.
  base::Async<SystemCallError> rows(std::string_view path, description::Table &into,
                                    uint64_t first = 0, uint64_t count = UINT64_MAX,
                                    uint64_t *generation = nullptr);

  // An editor's lines, as rows reads a table's rows. kNoCall for a control without lines.
  base::Async<SystemCallError> lines(std::string_view path, description::Lines &into,
                                     uint64_t first = 0, uint64_t count = UINT64_MAX,
                                     uint64_t *generation = nullptr);

  // The picture a control shows, made to fit `width` by `height` pixels as Automation.image makes
  // it, over as many answers as it takes. A picture that changes between two starts it over, at
  // most a few times. kNoCall for a control without one.
  base::Async<SystemCallError> image(std::string_view path, uint32_t width, uint32_t height,
                                     description::Pixels &into);

  // Sorts a table, by a column's key, and closes what is open over the window, or the window, as
  // Automation.dismiss does.
  base::Async<SystemCallError> sort(std::string_view path, const description::Order &order,
                                    uint64_t *generation = nullptr);
  base::Async<SystemCallError> dismiss();

  // Automation.set and execute, with the generation once the window has rebuilt after them.
  base::Async<SystemCallError> set(std::string_view path, std::string_view value,
                                   uint64_t *generation = nullptr);
  base::Async<SystemCallError> execute(std::string_view path, description::Action action,
                                       uint64_t *generation = nullptr);

  // The generation once it differs from `since`, and once no work an action started is under way.
  base::Async<SystemCallError> changed(uint64_t since, uint64_t &generation);
  base::Async<SystemCallError> settle(uint64_t *generation = nullptr);

  // As Desktop's: destroy it once finished() and no call made on it is still waiting to resume, or
  // once its executor has drained.
  void stop();
  bool finished() const;

private:
  struct State;
  base::Async<SystemCallError> fetch(std::string path, description::Node &into, uint32_t depth,
                                     size_t first, uint64_t &generation);
  base::Async<SystemCallError> complete(description::Node &node, uint32_t depth,
                                        uint64_t generation);
  std::unique_ptr<State> state_;
};
} // namespace desktop::automation
