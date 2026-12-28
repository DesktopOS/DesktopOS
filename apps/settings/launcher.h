/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Launcher page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <memory>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Launcher page, which stands in for system.launcher: each application that
// can be in the launcher's Apps, by where it comes from, and whether it is, which acts at once. See
// README.md#launcher.
namespace desktop::settings {

class LauncherPage {
public:
  // The page, for FormWindow's options. It redraws through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

private:
  struct Shown {
    std::string name;
    // What system.launcher names it by (applications::Entry::identity).
    std::string identity;
    // For an application in Linux, the environment it is in and its desktop entry.
    std::string origin;
    // Whether the launcher lists it, which its checkbox is bound to.
    std::shared_ptr<bool> listed;
  };
  struct Group {
    std::string name;
    std::vector<Shown> applications;
  };

  // Reads the catalog and system.launcher again.
  void load();
  std::vector<ui::Element> view();
  // Writes what the checkbox of `application` says to system.launcher, leaving the rest as they
  // are there.
  void save(const Shown &application);

  ui::WindowHost *host_ = nullptr;
  ui::Lifetime lifetime_;
  // The system's, the installed bundles', and then those each application keeps for itself.
  std::vector<Group> groups_;
  std::string status_;
};
} // namespace desktop::settings
