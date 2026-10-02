/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Task contexts, one shown at a time
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "floating.h"
#include "layout.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::compositor {

// One task context: its own tree of stacks, its own floating layer, and the window that had focus
// when it was last left.
struct Workspace {
  // Fixed for the workspace's life, so a caller that names one by it reaches that one even after
  // others are made or deleted. Positions change; identifiers do not.
  uint32_t identifier = 0;
  std::string name;
  Layout layout;
  Floating floating;

  // The window focused here when it was last shown, or the last sent here. Possibly gone: the
  // caller checks it is still held before using it.
  uint32_t focus = 0;

  bool holds(uint32_t window) const { return layout.holds(window) || floating.holds(window); }

  // A window's area in whichever of the two holds it, or empty.
  Rectangle areaOf(uint32_t window) const {
    return layout.holds(window) ? layout.areaOf(window) : floating.areaOf(window);
  }
};

// The workspaces, in the order a person arranged them, and which one is shown. Each window with a
// frame is in exactly one; the panel and overlays are in none. See services/windows.md.
//
// Placement only, like Layout: which windows are on screen follows from which workspace is shown,
// and the compositor does the configuring, focusing and drawing. Tested on the build machine.
class Workspaces {
public:
  // Bounds a name, and how many there can be, so a client cannot grow either without limit.
  static constexpr size_t kMaximumName = 64;
  static constexpr size_t kMaximumCount = 32;

  // Starts with one workspace, with the default name.
  Workspaces();

  // The area below the panel, in logical units. Every workspace follows it, so one shown is already
  // laid out for the screen it appears on.
  void resize(uint32_t width, uint32_t height);

  size_t count() const { return workspaces_.size(); }

  // The workspace shown, and its position.
  Workspace &shown() { return workspaces_[shown_]; }
  const Workspace &shown() const { return workspaces_[shown_]; }
  size_t position() const { return shown_; }

  // In order.
  const std::vector<Workspace> &all() const { return workspaces_; }
  Workspace &at(size_t position) { return workspaces_[position]; }

  // The position of the workspace with this identifier, or count() if there is none.
  size_t find(uint32_t identifier) const;

  // The workspace holding a window, or null when none does, as for the panel and overlays.
  Workspace *holding(uint32_t window);
  const Workspace *holding(uint32_t window) const;

  // Whether a window is on screen: in the workspace shown, and on screen within it. A window held
  // by no workspace is not, which the caller decides for the panel and overlays.
  bool visible(uint32_t window) const;

  // Adds a workspace after the last, named `name` or, when that is empty, "Workspace" and the
  // lowest number no other has. Returns its position, or count() when there are already
  // kMaximumCount or the name is too long. Does not show it.
  size_t create(std::string_view name = {});

  // Renames a workspace. False for an unknown position, or an empty or overlong name.
  bool rename(size_t position, std::string_view name);

  // Shows a workspace. False for an unknown position; showing the one shown changes nothing and
  // returns true.
  bool show(size_t position);

  // Deletes a workspace. Its windows go to the one before it, or after it for the first: tiled ones
  // as tabs of that workspace's focused stack, and floating ones floating where they were. If it
  // was shown, that workspace is shown instead. False, changing nothing, for an unknown position or
  // the only workspace.
  bool erase(size_t position);

  // Moves a window to another workspace: a tiled one as the last tab of the stack focused there,
  // shown; a floating one floating where it was. It becomes that workspace's focus. False, changing
  // nothing, for a window no workspace holds, an unknown position, or the workspace it is in.
  //
  // `successor` is set to the window its old stack now shows, or zero, as Layout::remove returns.
  bool send(uint32_t window, size_t position, uint32_t &successor);

  // Forgets a window wherever it is. Returns what Layout::remove does.
  uint32_t forget(uint32_t window);

  // Counts every change to the names, order or shown workspace, from 1, so a follower can wait
  // for the next. Window placement does not count.
  uint32_t generation() const { return generation_; }

  // Whether a name may be given: not empty, and no longer than kMaximumName bytes.
  static bool acceptable(std::string_view name) {
    return !name.empty() && name.size() <= kMaximumName;
  }

private:
  // Moves a window into `to` without regard to where it was.
  static void receive(Workspace &to, uint32_t window, bool floating, const Rectangle &area);

  std::string defaultName() const;

  std::vector<Workspace> workspaces_;
  size_t shown_ = 0;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t nextIdentifier_ = 1;
  uint32_t generation_ = 1;
};
} // namespace desktop::compositor
