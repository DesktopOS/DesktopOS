/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mouse page
 *   Desktop Settings
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <map>
#include <memory>
#include <pointer.capnp.h>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Mouse page, in place of system.mouse's settings: each mouse, pointing stick
// and tablet the compositor reads, as Compositor.pointers lists them, with the settings that apply
// to it, which it keeps by the pointer's identity in system.mouse.devices. See README.md#mouse.
namespace desktop::settings {

class MousePage {
public:
  explicit MousePage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

  // A speed as the page shows it beside its slider, such as "1.25x".
  static std::string speedName(double speed);

private:
  // A pointer as Compositor.pointers lists it.
  struct Shown {
    std::string identity;
    std::string name;
    ::PointerKind kind = ::PointerKind::MOUSE;
    bool wheel = false;
  };

  // A pointer's settings as its controls show them, each made once and kept, since the controls
  // bind to them.
  struct Controls {
    ui::State<float> speed{1};
    ui::State<bool> acceleration{true};
    ui::State<bool> naturalScrolling{false};
    ui::State<bool> wheelAcceleration{true};
  };

  std::vector<ui::Element> view();
  ui::Element pointerView(const Shown &pointer, Controls &controls);

  // Reads the pointers again, and each one's settings as saved.
  void refresh();
  base::Async<bool> read();
  void load(const Shown &pointer, Controls &controls);

  // Writes `value` as `key` of the pointer's entry in system.mouse.devices, saving it to the user's
  // settings file, which the compositor follows. Says in the status bar what it could not.
  void write(const std::string &identity, std::string_view key, Value value);

  // A speed is written once its slider stops moving, as the form's sliders are, so that a drag is
  // written once.
  void settle(const std::string &identity);
  base::Async<bool> writeWhenSettled(std::weak_ptr<bool> lifetime);

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::string status_;
  ui::Lifetime lifetime_;
  std::vector<Shown> pointers_;
  std::map<std::string, std::unique_ptr<Controls>> controls_;
  base::Timer timer_;
  // The speeds moved and not yet written, by identity.
  std::vector<std::string> unsettled_;
  bool loaded_ = false, busy_ = false, settling_ = false;
};
} // namespace desktop::settings
