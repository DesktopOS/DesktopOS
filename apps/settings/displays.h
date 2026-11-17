/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Displays page
 *   Desktop Settings
 **********************************************************/
#pragma once
#include "arrangement.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <map>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Displays page: the displays the compositor composes onto, as
// Compositor.outputs reports them, which a person arranges by dragging their picture and gives each
// a scale. See README.md#displays.
namespace desktop::settings {

class DisplaysPage {
public:
  explicit DisplaysPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

  // The scales the page offers, in 120ths, and how it names them: the presets system.display's
  // schema gives its scales.
  static const std::vector<std::pair<uint32_t, std::string>> &scales();

private:
  // What the page asks for: the displays again, after placing one or giving one a scale.
  struct Request {
    std::optional<uint32_t> place;
    int32_t x = 0, y = 0;
    std::optional<std::string> scaled;
    uint32_t scale = 0;
  };

  std::vector<ui::Element> view();
  void perform(Request request);
  base::Async<bool> run(Request request);
  // Writes `scale` for `display`: system.display.scale for the built-in display, or for the first
  // where none is built in, and system.display.monitors otherwise. False with `why` if it could
  // not.
  bool writeScale(const ShownDisplay &display, uint32_t scale, std::string &why);

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::string status_;
  ui::Lifetime lifetime_;
  std::vector<ShownDisplay> displays_;
  // Each display's scale as its drop-down shows it, by identity.
  std::map<std::string, ui::State<std::string>> chosen_;
  bool loaded_ = false, busy_ = false;
};
} // namespace desktop::settings
