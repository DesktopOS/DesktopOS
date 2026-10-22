#pragma once
#include "bar.h"
#include "wireless.h"
#include <algorithm>
#include <base/power.h>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::shell {

// What the bar and the surfaces it opens are made of: the workspace buttons and their menu with its
// rename dialog, Quick Launch, the current window, the brightness and volume sliders, and Wi-Fi.
// The launcher is apart; see launcher.md.
//
// The views share the state they are drawn from: the battery the bar draws is the reading the shell
// last asked for, and the sliders show the values their services own.
class Model {
public:
  ui::Lifetime lifetime;
  WirelessModel wireless;

  std::function<void()> launcher;
  std::function<void()> dismiss;
  std::function<void()> brightnessMenu;
  std::function<void()> brightened;
  std::function<void()> volumeMenu;
  std::function<void()> volumeChanged;
  std::function<void()> mutedChanged;
  std::function<void()> workspaceMenu;
  std::function<void(uint32_t)> showWorkspace;
  std::function<void()> newWorkspace;
  std::function<void(uint32_t)> renameWorkspace;
  std::function<void()> renamed;
  std::function<void(uint32_t)> deleteWorkspace;
  std::function<void(uint32_t)> resetWorkspace;
  std::function<void()> currentMenu;
  std::function<void(size_t)> launchPinned;
  std::function<void(size_t)> unpin;
  std::function<void(size_t, size_t)> movePinned;
  std::function<void()> pinCurrent;
  std::function<void()> unpinCurrent;

  // The compositor's workspaces in order, with how many windows each holds, and the identifier of
  // the one shown. Empty until it answers, which keeps the workspace buttons off the bar.
  struct Workspace {
    uint32_t identifier = 0;
    std::string name;
    uint32_t windows = 0;
  };
  std::vector<Workspace> workspaces;
  uint32_t shownWorkspace = 0;

  // The workspace the rename dialog names, and the name being typed in it.
  uint32_t renaming = 0;
  ui::State<std::string> draft{""};

  // The current window, as the compositor reports it, and its program's icon, or null for the
  // generic one. No window, as before the compositor answers, keeps its button off the bar.
  //
  // Whether its program has a launcher entry, which is what Quick Launch starts, and whether it is
  // already there.
  struct Current {
    uint32_t window = 0;
    std::string title;
    std::string application;
    std::shared_ptr<const drawing::Icon> icon;
    bool pinnable = false;
    bool pinned = false;
  };
  Current current;

  // The programs on Quick Launch, in order, which system.panel.quickLaunch names: each as the
  // Loader names it, with its launcher entry's name and icon. One with no entry is left out.
  struct Pinned {
    std::string program;
    std::string name;
    std::shared_ptr<const drawing::Icon> icon;
  };
  std::vector<Pinned> quickLaunch;

  // Whether the display has a backlight the system sets, which puts the brightness icon on the bar,
  // and the brightness as a percentage, which the slider shows and changes.
  bool backlight = false;
  ui::State<float> brightness{100};

  // Available once the audio service answers, even without a connected output device. Muting
  // keeps the volume, which the slider goes on showing.
  bool audio = false;
  ui::State<float> volume{100};
  ui::State<bool> muted{false};

  // How wide text is, once the bar has been drawn with a font, which centres the percentage over
  // the slider. Zero before then.
  std::function<float(std::string_view)> measure;

  // Whether the clock shows 24-hour time, from system.time.twentyFourHour, rather than 12-hour time
  // with AM or PM.
  bool twentyFourHour = false;

  // The power service's last reading. False until it answers, which keeps the battery off the bar
  // on a machine without one, and before the first reading.
  bool battery = false;
  power::Battery reading;

  // Whether the machine is running from an AC adapter, which the service reports apart from any
  // battery.
  bool mains = false;
  bool acPresent = false;

  // The battery charge as a fraction, or negative when the firmware reports no reading. A percent
  // of 255 is not empty; see services/power/power.capnp.
  float charge() const {
    return (reading.percent > 100) ? -1.0f : (static_cast<float>(reading.percent) / 100.0f);
  }

  // What the battery icon shows in its middle. Charging takes priority; otherwise an online AC
  // adapter shows the plug regardless of the battery's charge level.
  ui::Supply supply() const {
    if (reading.charging) {
      return ui::Supply::Charging;
    }

    return mains ? ui::Supply::Mains : ui::Supply::Battery;
  }

  // The battery icon's label. Not drawn, but it names the element.
  std::string batteryName() const {
    if (reading.percent > 100) {
      return "Battery: no reading";
    }

    auto name = "Battery: " + std::to_string(reading.percent) + "%";
    switch (supply()) {
    case ui::Supply::Charging:
      return name + ", charging";
    case ui::Supply::Mains:
      return name + ", plugged in";
    case ui::Supply::Battery:
      break;
    }

    return name;
  }

  std::string batteryTooltip() const {
    std::string text = batteryName();
    if (reading.percent > 100) {
      if (reading.charging) {
        text += ", charging";
      } else if (mains) {
        text += ", plugged in";
      }
    }
    if (!reading.charging && reading.discharging) {
      text += ", discharging";
    } else if (!reading.charging && !mains) {
      text += ", idle";
    }
    if (reading.critical) {
      text += " (critical)";
    }
    text += "\nAC adapter: ";
    text += !acPresent ? "unavailable" : mains ? "online" : "offline";
    if (!reading.model.empty()) {
      text += "\nModel: " + reading.model;
    }
    if (!reading.serial.empty()) {
      text += "\nSerial: " + reading.serial;
    }
    const char *unit = reading.milliwattHours ? " mWh" : " mAh";
    if (reading.lastFull) {
      text += "\nCharge: " + std::to_string(reading.remaining) + " / " +
              std::to_string(reading.lastFull) + unit;
    }
    if (reading.designCapacity) {
      text += "\nDesign capacity: " + std::to_string(reading.designCapacity) + unit;
      if (reading.lastFull) {
        text += " (full charge " +
                std::to_string(uint64_t(reading.lastFull) * 100 / reading.designCapacity) +
                "% of design)";
      }
    }
    char value[96];
    if (reading.rate) {
      if (reading.milliwattHours || reading.voltage) {
        double watts = reading.milliwattHours ? reading.rate / 1000.0
                                              : double(reading.rate) * reading.voltage / 1000000.0;
        std::snprintf(value, sizeof(value), "\nRate: %.2f W", watts);
        text += value;
      } else {
        text += "\nRate: " + std::to_string(reading.rate) + " mA";
      }
    } else {
      text += "\nRate: unknown";
    }
    if (reading.seconds && (reading.charging || reading.discharging)) {
      std::snprintf(value, sizeof(value), "\nEstimated time %s: %u h %02u min",
                    reading.charging ? "to full" : "remaining", reading.seconds / 3600,
                    (reading.seconds / 60) % 60);
      text += value;
    }
    if (reading.voltage) {
      std::snprintf(value, sizeof(value), "\nVoltage: %.2f V", reading.voltage / 1000.0);
      text += value;
    }
    return text;
  }

  // An action that calls `action` if it is set when it runs.
  ui::Action call(std::function<void()> &action) {
    return {lifetime.token(), [&action] {
              if (action) {
                action();
              }
            }};
  }

  // An icon for each program on Quick Launch, after the launcher's, which opens it as the launcher
  // does. A secondary press moves it or takes it off.
  void quickLaunchButtons(std::vector<ui::Element> &children) {
    for (size_t index = 0; index < quickLaunch.size(); ++index) {
      const auto &pinned = quickLaunch[index];
      auto at = [this, index](auto &action, auto... more) {
        return ui::Action{lifetime.token(), [&action, index, more...] {
                            if (action) {
                              action(index, more...);
                            }
                          }};
      };
      std::vector<ui::Element> menu{
          ui::menuItem("left", "Move Left", at(movePinned, index - 1), index > 0),
          ui::menuItem("right", "Move Right", at(movePinned, index + 1),
                       index + 1 < quickLaunch.size()),
          ui::separator("moving"), ui::menuItem("unpin", "Unpin from Quick Launch", at(unpin))};
      auto button = bar::application("quick-" + std::to_string(index), pinned.name, pinned.icon,
                                     false, at(launchPinned), std::move(menu));
      button.tooltip = pinned.name;
      children.push_back(std::move(button));
    }
  }

  // A workspace's name, or empty for one the compositor has not listed.
  std::string nameOf(uint32_t identifier) const {
    for (const auto &workspace : workspaces) {
      if (workspace.identifier == identifier) {
        return workspace.name;
      }
    }
    return {};
  }

  // What a secondary press on a workspace's button offers, acting on that workspace, as the menu
  // the shown one's button opens does on it.
  std::vector<ui::Element> workspaceActions(uint32_t identifier) {
    auto on = [this, identifier](std::function<void(uint32_t)> &action) {
      return ui::Action{lifetime.token(), [&action, identifier] {
                          if (action) {
                            action(identifier);
                          }
                        }};
    };
    // The last workspace cannot be deleted, since every window must be in one.
    return {ui::menuItem("rename", "Rename\u2026", on(renameWorkspace)),
            ui::menuItem("delete", "Delete Workspace", on(deleteWorkspace), workspaces.size() > 1),
            ui::menuItem("reset", "Reset Arrangement", on(resetWorkspace)), ui::separator("making"),
            ui::menuItem("new", "New Workspace", call(newWorkspace))};
  }

  // A button for each workspace, in order. Pressing one shows it, and pressing the one shown opens
  // its menu. See apps/shell/README.md#workspaces.
  void workspaceButtons(std::vector<ui::Element> &children) {
    for (size_t index = 0; index < workspaces.size(); ++index) {
      const auto &workspace = workspaces[index];
      auto shown = workspace.identifier == shownWorkspace;
      auto button = bar::workspace("workspace-" + std::to_string(workspace.identifier),
                                   workspace.name, shown, workspace.windows == 0,
                                   {lifetime.token(),
                                    [this, identifier = workspace.identifier] {
                                      if (identifier == shownWorkspace) {
                                        if (workspaceMenu) {
                                          workspaceMenu();
                                        }
                                      } else if (showWorkspace) {
                                        showWorkspace(identifier);
                                      }
                                    }},
                                   workspaceActions(workspace.identifier));
      button.tooltip = workspace.name + "\n" +
                       (workspace.windows == 0   ? std::string("No windows")
                        : workspace.windows == 1 ? std::string("1 window")
                                                 : std::to_string(workspace.windows) + " windows");
      if (index < 9) {
        button.tooltip += "\nSuper+" + std::to_string(index + 1);
      }
      children.push_back(std::move(button));
    }
  }

  // The local time as the clock shows it, or for its tooltip with the date, the seconds and the
  // zone, in 12- or 24-hour time as twentyFourHour says. The day and a 12-hour clock's hour have no
  // leading zero.
  std::string clockNow(bool full = false) const {
    auto now = std::time(nullptr);
    const auto *local = std::localtime(&now);
    if (!local) {
      return "--:--";
    }
    const char *format =
        twentyFourHour ? (full ? "%H:%M:%S" : "%H:%M") : (full ? "%I:%M:%S %p" : "%I:%M %p");
    char time[32];
    std::strftime(time, sizeof(time), format, local);
    std::string text(!twentyFourHour && time[0] == '0' ? time + 1 : time);
    if (!full) {
      return text;
    }
    char date[64];
    char zone[32];
    std::strftime(date, sizeof(date), "%A, %B", local);
    std::strftime(zone, sizeof(zone), "%Z", local);
    return std::string(date) + " " + std::to_string(local->tm_mday) + ", " +
           std::to_string(local->tm_year + 1900) + "\n" + text + " " + zone;
  }

  // As wide as the clock's widest reading, so it does not move as the time changes.
  float clockWidth() const {
    if (!measure) {
      return kClockWidth;
    }
    auto widest =
        twentyFourHour ? measure("00:00") : std::max(measure("12:00 AM"), measure("12:00 PM"));
    return widest > 0 ? std::ceil(widest) : kClockWidth;
  }

  ui::Element view() {
    auto time = ui::label("clock", clockNow());
    time.tooltip = clockNow(true);
    time.width = clockWidth();

    std::vector<ui::Element> children;

    // The workspaces first, then the launcher.
    if (!workspaces.empty()) {
      workspaceButtons(children);
      children.push_back(bar::divider("workspaces-end"));
    }
    // The launcher's icon, which Super+Space also answers; see apps/shell/launcher.md.
    auto opener = ui::icon("launcher", ui::Icon::Launcher, "Launcher", {lifetime.token(), [this] {
                                                                          if (launcher) {
                                                                            launcher();
                                                                          }
                                                                        }});
    opener.tooltip = "Launcher (Super+Space)";
    children.push_back(std::move(opener));
    quickLaunchButtons(children);

    // The current window's icon and title, which opens its menu below the bar, as Super+M opens it
    // below the window's icon.
    if (current.window) {
      children.push_back(bar::divider("current-start"));
      auto pinning =
          current.pinned
              ? ui::menuItem("unpin", "Unpin from Quick Launch", call(unpinCurrent))
              : ui::menuItem("pin", "Pin to Quick Launch", call(pinCurrent), current.pinnable);
      auto named = bar::application("current", current.title, current.icon, true, call(currentMenu),
                                    {std::move(pinning)});
      named.tooltip =
          (current.title.empty() ? current.application : current.title) + "\nMenu (Super+M)";
      children.push_back(std::move(named));
    }

    // Everything after this is at the right edge, since a row divides leftover width among
    // zero-width children and this is the only one.
    children.push_back(ui::spacer("gap"));

    // Absent rather than empty on a machine with no battery.
    if (battery) {
      auto level = ui::icon("battery", ui::Icon::Battery, batteryName(), {}, charge(), supply());
      level.tooltip = batteryTooltip();
      children.push_back(std::move(level));
    }

    // Absent on a display whose backlight the system cannot set.
    if (backlight) {
      auto icon =
          ui::icon("brightness", ui::Icon::Brightness, "Brightness", {lifetime.token(), [this] {
                                                                        if (brightnessMenu) {
                                                                          brightnessMenu();
                                                                        }
                                                                      }});
      icon.tooltip = "Brightness: " + std::to_string(std::lround(brightness.get())) + "%";
      children.push_back(std::move(icon));
    }

    if (audio) {
      auto icon = ui::icon("volume", muted.get() ? ui::Icon::VolumeMuted : ui::Icon::Volume,
                           "Volume", {lifetime.token(), [this] {
                                        if (volumeMenu) {
                                          volumeMenu();
                                        }
                                      }});
      icon.tooltip = "Volume: " + std::to_string(std::lround(volume.get())) + "%" +
                     (muted.get() ? " (muted)" : "");
      children.push_back(std::move(icon));
    }

    if (!wireless.radios.empty()) {
      children.push_back(wireless.icon());
    }

    children.push_back(std::move(time));

    return ui::row("bar", std::move(children));
  }

  // The surface the brightness icon opens: the percentage over a slider from 0 to 100, which the
  // arrow keys move a step and Page Up and Down ten, the step the brightness keys take.
  ui::Element brightnessView() {
    return levelView("brightness", "Brightness", brightness, brightened);
  }

  // Master volume uses the same percentage and keyboard steps as brightness, with a Mute check box
  // centred below the slider.
  ui::Element volumeView() {
    auto view = levelView("volume", "Volume", volume, volumeChanged);
    auto mute = ui::checkbox("mute", "Mute", muted.bind(), {lifetime.token(), mutedChanged});
    // No gaps beside the spacers, so the check box needs no more width than volumeWidth gives it.
    view.children.push_back(ui::row(
        "muting", {ui::spacer("before"), std::move(mute), ui::spacer("after")}, {.gap = 0}));
    return view;
  }

  ui::Element levelView(const char *id, const char *name, ui::State<float> &value,
                        const std::function<void()> &changed) {
    auto percent = std::to_string(std::lround(value.get())) + "%";
    auto width = measure ? std::ceil(measure(percent)) : 0.0f;
    auto shown = ui::label("percent", std::move(percent));
    shown.width = width;
    auto slider = ui::slider("level", name, value.bind(), 0, 100, 1, 10,
                             {lifetime.token(), changed}, ui::Orientation::Vertical);
    slider.height = kSliderHeight;
    // Spacers either side centre the percentage once it has a width.
    return ui::column(
        id, {ui::row("reading", {ui::spacer("before"), std::move(shown), ui::spacer("after")}),
             std::move(slider)});
  }

  // The menu the shown workspace's button opens: what its context menu offers, on the one shown.
  ui::Element workspacesView() {
    return ui::menu("workspaces", workspaceActions(shownWorkspace), {lifetime.token(), dismiss});
  }

  // The dialog Rename opens: the name, and Rename, the default, so Enter in the field renames.
  ui::Element renameView() {
    auto renaming = ui::defaultButton("confirm", "Rename",
                                      {lifetime.token(),
                                       [this] {
                                         if (renamed) {
                                           renamed();
                                         }
                                       }},
                                      !draft.get().empty());
    auto cancel = ui::button("cancel", "Cancel", {lifetime.token(), [this] {
                                                    if (dismiss) {
                                                      dismiss();
                                                    }
                                                  }});
    auto field =
        ui::field("name", "Workspace name", draft.bind(), {.compact = true, .maxLength = 64});
    return ui::column(
        "rename", {std::move(field), ui::row("buttons", {ui::spacer("before"), std::move(renaming),
                                                         std::move(cancel)})});
  }

  // Each surface's preferred size in logical units. The framework measures heights and divides
  // widths, but does not decide how large a window holding a column should be. Non-menu surfaces
  // use kPadding on every side: 22-unit buttons and the slider surfaces' 18-unit label, 4
  // apart. A dialog's title is in the caption the compositor draws around it.
  static constexpr float kPadding = 8;

  // The slider surfaces: wide enough for "100%" between the gaps either side, and a 131-unit
  // slider, whose thumb travels 120 units, below the 18-unit percentage.
  static constexpr float kSliderHeight = 131;
  static constexpr float kLevelWidth = 60;
  static constexpr float kLevelHeight = 2 * kPadding + 18 + 4 + kSliderHeight;

  // The volume surface adds the 18-unit Mute check box below the slider, which can be wider than
  // the percentage: its 22 units of box and gap before the label.
  static constexpr float kVolumeHeight = kLevelHeight + 4 + 18;
  float volumeWidth() const {
    return std::max(kLevelWidth, (measure ? std::ceil(measure("Mute")) : 0.0f) + 22 + 2 * kPadding);
  }

  // Menu rows share a selection gutter; a separator sets New Workspace apart from the actions on
  // the one shown.
  static constexpr float kWorkspacesWidth = 180;
  static constexpr float kWorkspacesHeight =
      2 * ui::MenuMetrics::kInset + 4 * ui::MenuMetrics::kRow + ui::MenuMetrics::kSeparator;

  // The rename dialog: the field over a row of buttons.
  static constexpr float kRenameWidth = 260;
  static constexpr float kRenameHeight = 2 * kPadding + 22 + 4 + 22;

  // The clock's width before the bar has a font to measure it with.
  static constexpr float kClockWidth = 64;
};
} // namespace desktop::shell
