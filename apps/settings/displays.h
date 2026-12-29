/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Display page
 *   Desktop Settings
 **********************************************************/
#pragma once
#include "arrangement.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <map>
#include <optional>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Display page, in place of system.display's settings: the displays the
// compositor composes onto, as Compositor.outputs reports them, which a person arranges by dragging
// their picture and gives each a resolution and scale, and the built-in display's brightness. See
// README.md#display.
namespace desktop::settings {

class DisplaysPage {
public:
  explicit DisplaysPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

  // How the page names a scale for `display`: its percentage, and where the display's EDID gives
  // its size, how many logical units an inch of it holds at that scale, as "160% (142 ppi)".
  static std::string scaleName(const ShownDisplay &display, uint32_t scale);

  // How the page names a mode, such as "2560 × 1440, 59.95 Hz", with " (subsampled color)" after it
  // where its color is sent with less detail than its brightness.
  static std::string modeName(const ShownMode &mode);
  // The mode `display` is at, as one of those it offers where it is one, so it is named as they
  // are.
  static ShownMode shownMode(const ShownDisplay &display);

private:
  // What the page asks for: the displays again, after placing one, or giving the display with an
  // identity a scale or a mode.
  struct Request {
    std::optional<uint32_t> place;
    int32_t x = 0, y = 0;
    std::optional<std::string> scaled;
    uint32_t scale = 0;
    std::optional<std::string> moded;
    ShownMode mode;
    // A color for the display with an identity: "automatic", a standard space or a profile's name.
    std::optional<std::string> colored;
    std::string color;
    // HDR on or off for the display with an identity.
    std::optional<std::string> ranged;
    bool hdr = false;
    // Variable refresh on or off for the display with an identity.
    std::optional<std::string> varied;
    bool variable = false;
  };

  std::vector<ui::Element> view();
  // The HDR controls of `display`, whose elements' keys start with `key`; none where it offers HDR
  // at no mode.
  std::vector<ui::Element> hdrView(const ShownDisplay &display, const std::string &key);
  // The variable refresh check box of a display whose mode offers it.
  ui::Element variableView(const ShownDisplay &display, const std::string &key);
  void perform(Request request);
  base::Async<bool> run(Request request);
  // Writes `value` as `key` of `display`'s entry in system.display.displays, saving it to the
  // user's settings file. False with `why` if it could not.
  bool writeDisplay(const ShownDisplay &display, std::string_view key, Value value,
                    std::string &why);
  // Saves the light of ordinary white in HDR for the display with `identity` as its slider shows
  // it.
  void writeWhite(const std::string &identity);
  // Saves the slider's brightness as system.display.brightness, if it moved.
  void writeBrightness();
  // Saves the night light's settings as its controls show them, and reads them back from the saved
  // settings.
  void writeNight();
  void readNight();
  // The night light's section of the page.
  ui::Element nightView();

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  std::string status_;
  ui::Lifetime lifetime_;
  std::vector<ShownDisplay> displays_;
  // Each display's scale and mode as their drop-downs show them, by identity.
  std::map<std::string, ui::State<std::string>> chosen_;
  std::map<std::string, ui::State<std::string>> chosenMode_;
  // Each display's color as its drop-down shows it, and the profiles found to offer.
  std::map<std::string, ui::State<std::string>> chosenColor_;
  std::vector<std::string> profiles_;
  // Each display's variable refresh as its check box shows it, by identity.
  std::map<std::string, ui::State<bool>> variable_;
  // Each display's HDR as its checkbox and slider show it, by identity.
  std::map<std::string, ui::State<bool>> hdr_;
  std::map<std::string, ui::State<float>> white_;
  // The built-in display's brightness as its slider shows it, and as last saved.
  ui::State<float> brightness_{100};
  // The night light as its controls show it: when, from and until, and how warm.
  ui::State<std::string> nightWhen_{"Off"};
  ui::State<std::string> nightFrom_{"21:00"};
  ui::State<std::string> nightTo_{"07:00"};
  ui::State<float> nightWarmth_{3400};
  double written_ = -1;
  bool loaded_ = false, busy_ = false;
};
} // namespace desktop::settings
