/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Media Extensions page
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

// The Settings window's Media Extensions page, which stands in for system.media: each media
// extension installed in /User/Apps, what it reads and decodes, and whether it is used, which acts
// at once. See README.md#media-extensions.
namespace desktop::settings {

class MediaPage {
public:
  // The page, for FormWindow's options. It redraws through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

private:
  struct Shown {
    std::string name, path;
    std::vector<std::string> reads, decodes, unknown;
    // Whether it is used, which its checkbox is bound to.
    std::shared_ptr<bool> used;
  };

  // Reads the catalog and system.media again.
  void load();
  std::vector<ui::Element> view();
  // Writes system.media's `disabled` from the checkboxes.
  void save();

  ui::WindowHost *host_ = nullptr;
  ui::Lifetime lifetime_;
  std::vector<Shown> extensions_;
  std::string status_;
};
} // namespace desktop::settings
