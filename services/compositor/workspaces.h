/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Task contexts, one shown on each output
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "arrangement.h"
#include "floating.h"
#include "layout.h"
#include <algorithm>
#include <cstdint>
#include <filesystem/name.h>
#include <functional>
#include <map>
#include <optional>
#include <settings/value.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::compositor {

// Application names and paths follow the filesystem's case-insensitive matching, while keeping the
// spelling of the first name remembered.
struct ApplicationLess {
  using is_transparent = void;

  bool operator()(std::string_view left, std::string_view right) const {
    return filesystem::compareNames(left, right) < 0;
  }
};

// Where one of an application's windows in a workspace was when it closed, for a window it opens
// there later: in a stack, or floating at an area.
struct Remembered {
  // The stack, or zero for floating at `area`.
  uint32_t stack = 0;
  Rectangle area;

  // Whether the window was fullscreen, so the next one is too, whatever its client asked for.
  bool fullscreen = false;

  // When it was remembered, which no other place shares, so a window that went back to it is
  // known by it and the stalest is forgotten first.
  uint64_t used = 0;
};

// What save() keeps of an open window beside where it is, and restore() gives back, for the window
// to be shown asleep there until its program comes back to it. See services/restore.md.
struct Sleeper {
  // Whose window it is, as its frame names it, and its title.
  std::string application;
  std::string title;

  // The id its program gave it (Window.setRestore), or empty.
  std::string id;

  // Whether its program starts only once a person asks for it.
  bool waits = false;

  bool operator==(const Sleeper &) const = default;
};

// One task context: its own tree of stacks, its own floating layer, and the window that had focus
// when it was last left. It is on one output, and shown there or hidden.
struct Workspace {
  // Fixed for the workspace's life, so a caller that names one by it reaches that one even after
  // others are made or deleted. Positions change; identifiers do not.
  uint32_t identifier = 0;
  std::string name;

  // The output it is on, by the number the caller gave that output; see Workspaces::resize.
  uint32_t output = 0;

  // Whether it is lent to a program for as long as it runs. See Workspaces::lend.
  bool lent = false;

  Layout layout;
  Floating floating;

  // The window focused here when it was last shown, or the last sent here. Possibly gone: the
  // caller checks it is still held before using it.
  uint32_t focus = 0;

  // The individual tiled or floating window occupying the whole display, or zero. Fullscreen
  // presentation does not change areaOf(), so toggling back restores the normal placement.
  uint32_t fullscreen = 0;

  // A valid fullscreen target, or zero if it has left this workspace.
  uint32_t fullScreen() const { return fullscreen && holds(fullscreen) ? fullscreen : 0; }

  // Enters fullscreen for a held window, selecting it if tiled. Zero leaves; an unknown window
  // changes nothing and returns false. Dialog eligibility and presentation belong to Screen.
  bool fullScreen(uint32_t window) {
    if (window && !holds(window)) {
      return false;
    }
    fullscreen = window;
    if (window) {
      layout.select(window);
    }
    return true;
  }

  // Where the windows of each application that has closed one here go back to, by the name the
  // Loader gives it: a place for each window, the one remembered last first, at most
  // Workspaces::kMaximumPlaces. Two windows that were tabs of one stack are two places naming it.
  // Every stack named is kept in the layout, so it collapses rather than going when it empties.
  std::map<std::string, std::vector<Remembered>, ApplicationLess> remembered;

  // Whether a person last floated each application's windows here, rather than tiling them, the
  // most recent choice last and spelled as it was made.
  std::vector<std::pair<std::string, bool>> floats;

  // Whether a person last floated an application's windows here, tiled them, or neither.
  std::optional<bool> floatsFor(std::string_view application) const {
    for (const auto &[name, chosen] : floats) {
      if (filesystem::sameName(name, application)) {
        return chosen;
      }
    }
    return std::nullopt;
  }

  bool holds(uint32_t window) const { return layout.holds(window) || floating.holds(window); }

  // A window's area in whichever of the two holds it, or empty.
  Rectangle areaOf(uint32_t window) const {
    return layout.holds(window) ? layout.areaOf(window) : floating.areaOf(window);
  }
};

// Where the panel shows a workspace, by its identifier, as a rectangle of the panel in logical
// units: dropping a window dragged by its caption or tab there sends it to that workspace. See
// Window.setWorkspaceTargets.
struct WorkspaceTarget {
  uint32_t workspace = 0;
  Rectangle area;

  bool operator==(const WorkspaceTarget &) const = default;
};

// How long a dragged window has been held over a workspace's target on the panel, so that workspace
// can be shown with the window once it has been held there for kDelay, as a folder opens when a
// file is held over it. Times are monotonic microseconds. Tested on the build machine.
class Spring {
public:
  static constexpr uint64_t kDelay = 600'000;

  // Follows a drag of `window`: `workspace` is the identifier of the workspace whose target the
  // pointer is over, or zero for none. Moving onto a target starts the delay, and moving off it or
  // onto another starts it again. Returns when the delay ends if this started it, and zero
  // otherwise.
  uint64_t hold(uint32_t window, uint32_t workspace, uint64_t now) {
    if (window == window_ && workspace == workspace_) {
      return 0;
    }
    window_ = window;
    workspace_ = workspace;
    since_ = now;
    return deadline();
  }

  // Forgets the target, as when the drag ends.
  void release() {
    window_ = 0;
    workspace_ = 0;
  }

  // When the delay for the target held ends, or zero when none is held.
  uint64_t deadline() const { return workspace_ ? since_ + kDelay : 0; }

  // Once the target has been held for kDelay, its workspace, with `window` set to the window held
  // over it, after which the target is forgotten; zero before then.
  uint32_t due(uint64_t now, uint32_t &window) {
    if (!workspace_ || now < deadline()) {
      return 0;
    }
    auto workspace = workspace_;
    window = window_;
    release();
    return workspace;
  }

private:
  uint32_t window_ = 0;
  uint32_t workspace_ = 0;
  uint64_t since_ = 0;
};

// The workspaces, in the order a person arranged them, the output each is on, and which one each
// output shows. Each window with a frame is in exactly one; the panel and overlays are in none. See
// services/windows.md.
//
// Outputs are numbers the caller chooses, which this only compares. Each output it knows shows one
// of its workspaces, and one output is current, the one a person is working on: shown() is the
// workspace it shows, and new workspaces and windows go there. Positions count the whole list,
// whatever output each workspace is on, so a workspace's number stays as outputs come and go.
//
// Each output also has the identity of the display it shows, and the identities of every output
// make a set. For each set seen it keeps a record of which workspaces each display held, in order,
// and which it showed, following every change while the set is connected; when a set connects
// again, its record puts the workspaces it names back. Records go with what save() keeps.
//
// Each workspace remembers where applications' windows were when they closed, and whether a person
// last floated or tiled each application's windows there; open() places a new window by both. All
// of it, with every tree, is what save() returns and restore() takes back.
//
// Placement only, like Layout: which windows are on screen follows from which workspace is shown,
// and the compositor does the configuring, focusing, drawing and file handling. Tested on the build
// machine.
class Workspaces {
public:
  // Bounds a name, and how many there can be, so a client cannot grow either without limit.
  static constexpr size_t kMaximumName = 64;
  static constexpr size_t kMaximumCount = 32;

  // Bounds what each workspace remembers: the applications it has places for, the places of each,
  // and float choices, the stalest going first. Generous for the applications one person uses and
  // the windows of one they arrange.
  static constexpr size_t kMaximumRemembered = 64;
  static constexpr size_t kMaximumPlaces = 4;
  static constexpr size_t kMaximumChoices = 64;

  // How many sets of displays are remembered, the one connected longest ago forgotten first, and
  // the longest identity kept.
  static constexpr size_t kMaximumSets = 16;
  static constexpr size_t kMaximumIdentity = 128;

  // How open() placed a window.
  enum class Opened {
    // In the tree: a stack it went back to, or the one it was opened beside.
    kTiled,
    // Floating at the area open() was given, since its application's windows float or it asked to.
    kFloating,
    // Floating where one of its application's windows here was.
    kReturned,
  };

  // How a window asks to open, as Presentation in window.capnp, or for kTab, as the program that
  // had it opened asked.
  enum class Request {
    kNormal,
    kFullscreen,
    kFloating,
    kTab,
  };

  // Starts with output 0, current, showing one workspace with the default name, and naming no
  // display yet.
  Workspaces();

  // Sets the area below an output's panel, in logical units. Every workspace on the output follows
  // it, so one shown is already laid out for the screen it appears on. False for an output not
  // known.
  bool resize(uint32_t output, uint32_t width, uint32_t height);

  // Adds an output after the others, or with `first` before them, showing the display named
  // `identity` with an area as resize() takes. If the set of displays this makes has a record, the
  // record puts back the workspaces it names, and the output shows what it showed. Otherwise, or if
  // that leaves it with none, it shows a new workspace, or, when there are already kMaximumCount,
  // the last one no output shows. False, changing nothing, for an output already known, or when
  // every workspace is shown.
  bool add(uint32_t output, std::string_view identity, uint32_t width, uint32_t height,
           bool first = false);

  // Names the display an output shows, which changes the set as adding and taking away do. False
  // for an output not known or an identity longer than kMaximumIdentity.
  bool identify(uint32_t output, std::string_view identity);

  // Takes an output away. Its workspaces go to the first output left, hidden and keeping their
  // positions, except that one holding no windows and still named as create() names one is deleted.
  // Then the record of the set left, if there is one, puts back the workspaces it names. With
  // `follow`, the one the output showed is shown where it went instead, if it was kept. If it was
  // current, the output it went to is current. False, changing nothing, for an output not known or
  // the only one.
  bool remove(uint32_t output, bool follow);

  // The outputs, in the order they were added, the first being where an output taken away gives its
  // workspaces.
  std::vector<uint32_t> outputs() const;

  // The output a person is working on, which shown() is the workspace of. Making one current shows
  // nothing new. False for an output not known.
  uint32_t current() const { return current_; }
  bool focus(uint32_t output);

  size_t count() const { return workspaces_.size(); }

  // The workspace the current output shows, and its position.
  Workspace &shown() { return workspaces_[position()]; }
  const Workspace &shown() const { return workspaces_[position()]; }
  size_t position() const;

  // The workspace an output shows, or null for an output not known.
  Workspace *shownOn(uint32_t output);
  const Workspace *shownOn(uint32_t output) const;

  // In order.
  const std::vector<Workspace> &all() const { return workspaces_; }
  Workspace &at(size_t position) { return workspaces_[position]; }

  // The position of the workspace with this identifier, or count() if there is none.
  size_t find(uint32_t identifier) const;

  // The workspace holding a window, or null when none does, as for the panel and overlays.
  Workspace *holding(uint32_t window);
  const Workspace *holding(uint32_t window) const;

  // Whether a window is on screen: in a workspace an output shows, and on screen within it. A
  // window held by no workspace is not, which the caller decides for the panel and overlays.
  bool visible(uint32_t window) const;

  // Adds a workspace after the last, on the current output, named `name` or, when that is empty,
  // "Workspace" and the lowest number no other has. Returns its position, or count() when there are
  // already kMaximumCount or the name is too long. Does not show it.
  size_t create(std::string_view name = {});

  // Renames a workspace. False for an unknown position, or an empty or overlong name.
  bool rename(size_t position, std::string_view name);

  // Shows a workspace on its output, and makes that output current. False for an unknown position;
  // showing the one shown changes nothing else and returns true.
  bool show(size_t position);

  // Deletes a workspace. Its windows go to the one before it on its output, or after it for the
  // first there: tiled ones as tabs of that workspace's focused stack, and floating ones floating
  // where they were. If it was shown, that workspace is shown instead. One lent is reclaimed.
  // False, changing nothing, for an unknown position or the only workspace on its output.
  bool erase(size_t position);

  // Adds a workspace as create() does, lent to a program that uses windows while they are off
  // screen: setAside() puts windows there, and new ones open there as tabs (open). It is not
  // saved: save() keeps what reclaiming it would leave.
  size_t lend(std::string_view name);

  // Moves a window to a lent workspace as send() does, remembering where it was: its stack, which
  // is kept meanwhile, and its place among the tabs there, or its area, and whether it was
  // fullscreen. False, changing nothing, as send() is, and for a workspace not lent.
  bool setAside(uint32_t window, size_t position, uint32_t &successor);

  // Moves a window from a lent workspace back to where setAside() took it from, shown by its stack
  // if it was, and fullscreen again if its workspace is not on screen. One that was not set aside,
  // or whose workspace or stack has gone, joins landing() instead, without hiding what is shown
  // there: a tiled one as a tab of the stack focused there, and a floating one where it floats.
  // False, changing nothing, for a window in no lent workspace, or with none but lent ones.
  // `successor` is as send() sets it.
  bool bringBack(uint32_t window, uint32_t &successor);

  // Ends a lent workspace: every window there is brought back, and it is deleted. If it was shown,
  // the workspace erase() would show is shown instead. One that is alone on its output, or with
  // none but lent ones to give its windows to, stays as any other, with a default name. False,
  // changing nothing, for one not lent.
  bool reclaim(size_t position);

  // Where a window in a lent workspace goes that was not set aside: the workspace shown, or if that
  // is lent the nearest that is not, on its output first. count() when every one is lent.
  size_t landing() const;

  // Moves a workspace to another output, keeping its position. One shown is shown there, and that
  // output becomes current; its own output then shows the workspace before it there, or after it
  // for the first, or, having no other, the one the other output showed, which the two exchange.
  // False, changing nothing, for an unknown position or output, or the output it is on.
  bool move(size_t position, uint32_t output);

  // Moves a window to another workspace: a tiled one as Layout::arrive places it beside the stack
  // focused there, shown, or in a lent workspace as a tab; a floating one floating where it was. It
  // becomes that workspace's focus, and has gone back to no place there. False, changing nothing,
  // for a window no workspace holds, an unknown position, or the workspace it is in.
  //
  // `successor` is set to the window its old stack now shows, or zero, as Layout::remove returns.
  bool send(uint32_t window, size_t position, uint32_t &successor);

  // Where a window dragged to a point of the panel, in its logical units, would be sent: the first
  // target holding the point that names a workspace other than the one holding the window. Null
  // for none, as for a window no workspace holds.
  const WorkspaceTarget *targetAt(std::span<const WorkspaceTarget> targets, uint32_t window,
                                  int32_t x, int32_t y) const;

  // Places a new window with a frame in the workspace shown on the current output, for an
  // application named as the Loader names it. It goes back to the first of the application's places
  // there that no other window of it open there went back to: into the stack named, which takes
  // back its space if it collapsed, or floating at the area. With no such place, and for an
  // application with no name, it goes beside the stack holding `beside` as Layout::arrive places
  // it. A person's choice to float or tile the application's windows in that workspace overrides
  // either: one floated goes back only to floating, at `floating` when no place is free, and one
  // tiled only to a stack. Dialogs are not placed this way.
  //
  // The window enters fullscreen when it goes back to a place it was fullscreen in, or, when no
  // place is free, when it asks to; a place that was not fullscreen overrides the request.
  //
  // A window that asks to float floats at `floating`, and is kept apart from its application as a
  // dialog is: nothing remembered or chosen for the application moves it, and closing it, floating
  // it or putting it in the tree records nothing for the application.
  //
  // One opened as a tab joins the stack holding `beside`, whatever is remembered or chosen for its
  // application. Where `beside` is not tiled in the workspace shown, it opens as any other does.
  //
  // A window opening `behind`, without the focus, never divides the screen: with no place free it
  // joins the stack holding `beside` as Layout::add does.
  Opened open(uint32_t window, std::string_view application, uint32_t beside,
              const Rectangle &floating, Request request = Request::kNormal, bool behind = false);

  // Places a new window in a lent workspace: as a tab, shown, of the stack focused there, whatever
  // was asked or chosen for its application. A window that asked to float is kept apart from its
  // application, as open() keeps it. False, changing nothing, for a workspace not lent.
  bool openAside(uint32_t window, std::string_view application, size_t position,
                 Request request = Request::kNormal);

  // Forgets a window wherever it is, remembering where it was for its application and whether it
  // was fullscreen: the place it went back to moves there and becomes the first, and one that went
  // back to none adds a place first, the stalest going past kMaximumPlaces. One set aside is
  // remembered where it was taken from, and nothing is remembered in a lent workspace. Returns
  // what Layout::remove does.
  uint32_t forget(uint32_t window);

  // Records that a person floated a window or put it in the tree, so its application's next window
  // in the workspace holding it opens the same way. Does nothing for a window opened without an
  // application, or asking to float, or one no workspace holds.
  void floated(uint32_t window, bool floats);

  // The application a window was opened for, or empty.
  std::string_view applicationOf(uint32_t window) const;

  // Forgets where applications go in a workspace: what it remembers, its float choices, and its
  // collapsed stacks. Its windows stay where they are. False for an unknown position.
  bool reset(size_t position);

  // Everything that persists: each workspace's identifier, name and tree, where applications go
  // back to in it and whether fullscreen, its float choices, which is shown on the current output,
  // and the records of the sets of displays, the one connected now as it is. Each window still open
  // counts as closed where it is, so its application goes back there, the one focused last in its
  // workspace counting as the last to close.
  //
  // And the windows `describe` gives something for, where each is, in the order of their tabs and
  // the order they float in. Without it, none.
  using Describe = std::function<std::optional<Sleeper>(uint32_t window)>;
  settings::Value save(const Describe &describe = {}) const;

  // Replaces the workspaces and records with saved ones, all the workspaces on the first output,
  // which shows the one that was shown and becomes current; every other output shows a new
  // workspace, as one added does. Then the record of the set connected now, if any, puts back the
  // workspaces it names. Workspaces keep their identifiers. Every stack starts collapsed, so the
  // screen is empty until windows open. Windows open now are placed again in the workspace shown,
  // tiled ones as open() would and floating ones where they are; the one fullscreen in the
  // workspace that was shown asks to be again. False, changing nothing, with `why` set, for an
  // invalid document. Case variants of an application are merged, with the last entry's places or
  // float choice used.
  //
  // The windows saved with it are given to `settle`, before those open now are placed. One it gives
  // an identifier for is put where it was, as it was: the tab its stack shows, fullscreen, or
  // focused last. It has gone back to the place remembered for it.
  using Settle = std::function<uint32_t(const Sleeper &)>;
  bool restore(const settings::Value &saved, std::string &why, const Settle &settle = {});

  // The most windows one workspace is saved with.
  static constexpr size_t kMaximumSaved = 256;

  // How many sets of displays have records, for tests.
  size_t sets() const { return sets_.size(); }

  // Where the display an output shows sits among the others, in logical units, as the set of
  // displays connected now last had it: what place() kept, or, connecting a set again, what its
  // record kept. Nothing for a display never placed. place() keeps it, in the record too, and is
  // false for an unknown output. See services/windows.md, Workspaces.
  std::optional<arrangement::Spot> placed(uint32_t output) const;
  bool place(uint32_t output, arrangement::Spot at);

  // Counts every change to the names, order, outputs, shown workspaces or current output, from 1,
  // so a follower can wait for the next. Window placement does not count, but the caller can count
  // a change of its own, such as how many windows a workspace holds, with changed().
  uint32_t generation() const { return generation_; }
  void changed() { ++generation_; }

  // Whether a name may be given: not empty, and no longer than kMaximumName bytes.
  static bool acceptable(std::string_view name) {
    return !name.empty() && name.size() <= kMaximumName;
  }

private:
  // An output, the display it shows, its area, the identifier of the workspace it shows, and
  // where it sits, if it has been placed.
  struct Area {
    uint32_t output = 0;
    std::string identity;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t shown = 0;
    std::optional<arrangement::Spot> at;
  };

  // What a set of displays held: for each display, by identity, the workspaces on it in order, the
  // one it showed, and where it sat. `used` counts when the set was last connected, so the stalest
  // is forgotten first.
  struct Held {
    std::string identity;
    std::vector<uint32_t> workspaces;
    uint32_t shown = 0;
    std::optional<arrangement::Spot> at;
  };
  struct Set {
    std::vector<Held> displays;
    uint64_t used = 0;
  };

  // The set connected now as a record of it, with no displays when an output names no display.
  Set connected() const;

  // Whether a record is of the same displays as another.
  static bool same(const Set &one, const Set &other);

  // Records the set connected now as it is, before it changes.
  void record();

  // Puts back the workspaces the record of the set connected now names, if there is one, then
  // makes sure each output shows a workspace of its own and records the set. The output `arriving`
  // shows what the record says it showed; the others keep what they show while it is still theirs.
  void connect(std::optional<uint32_t> arriving = std::nullopt);

  // Whether an output can be given a workspace to show: one made, or one no output shows.
  bool spare() const { return workspaces_.size() < kMaximumCount || areas_.size() < count(); }

  Area *areaFor(uint32_t output);
  const Area *areaFor(uint32_t output) const;

  // Gives `area` a workspace to show: a new one, or the last no output shows. False when there is
  // neither.
  bool adopt(Area &area);

  // Puts a workspace on an output, laid out for its area.
  static void assign(Workspace &workspace, const Area &area);

  // The position of the workspace before `position` on its output, or else after it, or count().
  size_t neighbor(size_t position) const;

  // Places a window as open() does, setting `fullscreen` to what a remembered place says when one
  // is used.
  Opened place(uint32_t window, std::string_view application, uint32_t beside,
               const Rectangle &floating, bool behind, bool &fullscreen);

  // Moves a window into `to` without regard to where it was.
  static void receive(Workspace &to, uint32_t window, bool floating, const Rectangle &area);

  // The first of an application's places in `workspace` that no window of it held there other than
  // `window` went back to, or null.
  Remembered *unclaimed(Workspace &workspace, std::string_view application, uint32_t window);

  // Where a window is in a workspace, as a place remembered at `used`.
  static Remembered placeOf(const Workspace &workspace, uint32_t window, uint64_t used);

  // A window as saved: what is kept of it, where it was, what its places are remembered by, or
  // empty for one that asked to float, and whether its stack showed it and it was focused last.
  struct Saved {
    Sleeper window;
    std::string placedAs;
    Remembered place;
    bool shown = false;
    bool focused = false;
  };
  static std::optional<Saved> savedOf(const settings::Value &value);

  // Puts the windows saved with the workspace `identifier` names where they were.
  void settle(uint32_t identifier, const std::vector<Saved> &windows, const Settle &settle);

  // Records `place` first among `places`, replacing the place whose `used` is `took`, if there is
  // one, and dropping the stalest past kMaximumPlaces.
  static void put(std::vector<Remembered> &places, const Remembered &place, uint64_t took);

  // Remembers `place` in `workspace` for `application`, in place of the one it had whose `used` is
  // `took`, forgetting the stalest application when there are too many.
  void remember(Workspace &workspace, const std::string &application, uint64_t took,
                Remembered place);

  // Stops keeping a stack nothing in the workspace remembers and no window set aside was in.
  void release(Workspace &workspace, uint32_t stack) const;

  // A window setAside() moved, and where it was: the identifier of its workspace, its place there,
  // whose `used` is that of the place it had gone back to, or zero, the tabs after it in its stack,
  // and whether its stack showed it.
  struct Away {
    uint32_t window = 0;
    uint32_t workspace = 0;
    Remembered place;
    std::vector<uint32_t> after;
    bool shown = false;
  };

  // Takes a window's record from `away_`, or nothing for one not set aside. The caller releases its
  // stack.
  std::optional<Away> takeAway(uint32_t window);

  // Deletes a workspace holding no windows, showing the one at `neighbor` if it was shown.
  void drop(size_t position, size_t neighbor);

  std::string defaultName() const;

  std::vector<Workspace> workspaces_;
  std::vector<Area> areas_;
  uint32_t current_ = 0;
  uint32_t nextIdentifier_ = 1;
  uint32_t generation_ = 1;

  // The records of the sets of displays seen, and the count Set::used is taken from.
  std::vector<Set> sets_;
  uint64_t connections_ = 0;

  // The application of each window opened with one, and the place it went back to, by its
  // Remembered::used, or zero.
  struct Belonging {
    std::string application;
    uint64_t place = 0;
  };
  std::map<uint32_t, Belonging> applications_;

  // Counts places remembered, for Remembered::used.
  uint64_t clock_ = 0;

  // The windows set aside, in the order they were.
  std::vector<Away> away_;
};
} // namespace desktop::compositor
