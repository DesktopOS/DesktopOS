/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's About page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's About page: which build of the system this is, as a bug report names it.
// See README.md#about.
namespace desktop::settings {

class AboutPage {
public:
  explicit AboutPage(base::Executor &executor);

  // The page, for FormWindow's options. It asks the namespace for the seal through `host`, which
  // attach gives it once the window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

private:
  std::vector<ui::Element> view();
  // Asks the namespace for the system volume's seal, once.
  void load();
  base::Async<bool> read();

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  // What uname gives: the release, and the processor's architecture.
  std::string version_, architecture_;
  // The system volume's seal, or nothing where it has none or the namespace did not answer.
  std::string seal_;
  bool asked_ = false;
};
} // namespace desktop::settings
