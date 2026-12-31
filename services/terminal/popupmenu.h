/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Terminal's popup menu
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <ui/paint.h>
#include <vector>
#include <window/window.h>

namespace desktop::terminal {

// A menu below something in the Terminal's window, such as the mark of a finished command, whose
// text the Terminal draws itself. To end, call stop, and drain the executor before destroying it.
class PopupMenu {
public:
  struct Item {
    std::string name;
    bool enabled = true;
    std::function<void()> run;
  };

  // `owner` and `appearance` are the caller's and must outlive the menu.
  PopupMenu(base::Executor &executor, window::Window &owner, const ui::Appearance &appearance);
  ~PopupMenu();
  PopupMenu(const PopupMenu &) = delete;
  PopupMenu &operator=(const PopupMenu &) = delete;

  // Opens a menu of `items` below `anchor`, in the window's logical units, in place of any open.
  void open(window::PopupArea anchor, std::vector<Item> items);
  void close();

  // Draws in the appearance as it is now, from the next opening.
  void restyle();

  void stop();

private:
  struct Session;
  base::Task opening(Session &session, window::PopupArea anchor);
  base::Task releasing(Session &session);
  void forget(Session &session);

  base::Executor &executor_;
  window::Window &owner_;
  const ui::Appearance &appearance_;

  // Opened with the first menu.
  std::optional<ui::Fonts> fonts_;
  std::optional<ui::Pictures> pictures_;

  // The menu showing or opening, and those closed whose windows are still being released.
  std::unique_ptr<Session> session_;
  std::vector<std::unique_ptr<Session>> retiring_;
  bool stopped_ = false;
};

} // namespace desktop::terminal
