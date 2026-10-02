#pragma once
#include <base/power.h>
#include <cmath>
#include <ctime>
#include <string>
#include <ui/controls.h>
#include <vector>

namespace desktop::shell {

// What the bar and the surfaces it opens are made of: the power menu, the power button's dialog,
// the brightness slider, and the workspace menu with its rename dialog.
//
// One class rather than four, because the views share the state they are drawn from: what the power
// menu offers and what the dialog offers are the same two actions, the battery the bar draws is the
// reading the shell last asked for, and the brightness the slider shows is the compositor's.
class Model {
public:
  ui::State<std::string> name{""};
  ui::Lifetime lifetime;

  std::function<void(std::string)> launch;
  std::function<void()> menu;
  std::function<void()> shutdown;
  std::function<void()> restart;
  std::function<void()> dismiss;
  std::function<void()> brightnessMenu;
  std::function<void()> brightened;
  std::function<void()> workspaceMenu;
  std::function<void(uint32_t)> showWorkspace;
  std::function<void()> newWorkspace;
  std::function<void()> renameWorkspace;
  std::function<void()> renamed;
  std::function<void()> deleteWorkspace;
  std::function<void()> resetWorkspace;

  // The compositor's workspaces in order, and the identifier of the one shown. Empty until it
  // answers, which keeps the workspace button off the bar.
  struct Workspace {
    uint32_t identifier = 0;
    std::string name;
  };
  std::vector<Workspace> workspaces;
  uint32_t shownWorkspace = 0;

  // The name being typed in the rename dialog.
  ui::State<std::string> draft{""};

  // Whether the display has a backlight the system sets, which puts the brightness icon on the bar,
  // and the brightness as a percentage, which the slider shows and changes.
  bool backlight = false;
  ui::State<float> brightness{100};

  // How wide text is, once the bar has been drawn with a font, which centres the percentage over
  // the slider. Zero before then.
  std::function<float(std::string_view)> measure;

  // The power service's last reading. False until it answers, which keeps the battery off the bar
  // on a machine without one, and before the first reading.
  bool battery = false;
  power::Battery reading;

  // Whether the machine is running from an AC adapter, which the service reports apart from any
  // battery.
  bool mains = false;

  void submit() {
    if (name.get().empty() || !launch) {
      return;
    }
    auto submitted = name.get();
    name.set("");
    launch(std::move(submitted));
  }

  // The battery charge as a fraction, or negative when the firmware reports no reading. A percent
  // of 255 is not empty; see services/power/power.capnp.
  float charge() const {
    return (reading.percent > 100) ? -1.0f : (static_cast<float>(reading.percent) / 100.0f);
  }

  // What the battery icon shows in its middle. The plug is for a battery that is full, not merely
  // one on mains power that has stopped charging short of full, which shows its percentage.
  ui::Supply supply() const {
    if (reading.charging) {
      return ui::Supply::Charging;
    }

    return (mains && reading.percent == 100) ? ui::Supply::Mains : ui::Supply::Battery;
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

  // The shown workspace's name, or empty before the compositor has said.
  std::string shownName() const {
    for (const auto &workspace : workspaces) {
      if (workspace.identifier == shownWorkspace) {
        return workspace.name;
      }
    }
    return {};
  }

  static std::string clockNow() {
    auto now = std::time(nullptr);
    char text[32] = "--:--";
    if (const auto *local = std::localtime(&now)) {
      std::strftime(text, sizeof(text), "%H:%M", local);
    }

    return text;
  }

  ui::Element view() {
    // The button is as wide as its label; see ui::Tree::measure. It is the default, so Enter in
    // the field launches, and it is disabled while the field is empty, so an empty Enter does
    // nothing.
    auto launcher = ui::defaultButton("launch", "Launch", {lifetime.token(), [this] { submit(); }},
                                      !name.get().empty());

    auto field = ui::field("app", "App name", name.bind(), true);
    field.width = 184;

    auto time = ui::label("clock", clockNow());
    time.width = 48;

    std::vector<ui::Element> children;

    // The workspace shown, first on the bar, as wide as its name. It opens the workspace menu.
    if (!workspaces.empty()) {
      children.push_back(ui::button("workspace", shownName(), {lifetime.token(), [this] {
                                                                 if (workspaceMenu) {
                                                                   workspaceMenu();
                                                                 }
                                                               }}));
    }
    children.push_back(std::move(field));
    children.push_back(std::move(launcher));

    // Everything after this is at the right edge, since a row divides leftover width among
    // zero-width children and this is the only one.
    children.push_back(ui::spacer("gap"));
    children.push_back(std::move(time));

    // Absent on a display whose backlight the system cannot set.
    if (backlight) {
      children.push_back(
          ui::icon("brightness", ui::Icon::Brightness, "Brightness", {lifetime.token(), [this] {
                                                                        if (brightnessMenu) {
                                                                          brightnessMenu();
                                                                        }
                                                                      }}));
    }

    // Absent rather than empty on a machine with no battery.
    if (battery) {
      auto level = ui::icon("battery", ui::Icon::Battery, batteryName(), {}, charge());
      level.supply = supply();
      children.push_back(std::move(level));
    }

    children.push_back(ui::icon("power", ui::Icon::Power, "Power", {lifetime.token(), [this] {
                                                                      if (menu) {
                                                                        menu();
                                                                      }
                                                                    }}));

    return ui::row("bar", std::move(children));
  }

  // The menu the power icon opens: the two actions, stacked.
  ui::Element menuView() { return ui::column("menu", actions(false, kMenuWidth)); }

  // The dialog the power button raises: the same two actions plus Cancel. The button prompts rather
  // than acting, since it may have been pressed accidentally.
  ui::Element dialogView() {
    std::vector<ui::Element> children;
    for (auto &action : actions(true, kDialogWidth)) {
      children.push_back(std::move(action));
    }

    return ui::column("dialog", std::move(children));
  }

  // The surface the brightness icon opens: the percentage over a slider from 0 to 100, which the
  // arrow keys move a step and Page Up and Down ten, the step the brightness keys take.
  ui::Element brightnessView() {
    auto percent = std::to_string(std::lround(brightness.get())) + "%";
    auto width = measure ? std::ceil(measure(percent)) : 0.0f;
    auto shown = ui::label("percent", std::move(percent));
    shown.width = width;
    auto slider = ui::slider("level", "Brightness", brightness.bind(), 0, 100, 1, 10,
                             {lifetime.token(), [this] {
                                if (brightened) {
                                  brightened();
                                }
                              }});
    slider.height = kSliderHeight;

    // Spacers either side centre the percentage once it has a width.
    return ui::column("brightness", {ui::row("reading", {ui::spacer("before"), std::move(shown),
                                                         ui::spacer("after")}),
                                     std::move(slider)});
  }

  // The menu the workspace button opens: every workspace, the one shown marked with a bullet, then
  // the actions on the one shown. Choosing a workspace shows it.
  ui::Element workspacesView() {
    std::vector<ui::Element> children;
    for (const auto &workspace : workspaces) {
      auto shown = workspace.identifier == shownWorkspace;
      children.push_back(ui::button("workspace-" + std::to_string(workspace.identifier),
                                    (shown ? "\u2022 " : "") + workspace.name,
                                    {lifetime.token(), [this, identifier = workspace.identifier] {
                                       if (showWorkspace) {
                                         showWorkspace(identifier);
                                       }
                                     }}));
    }
    children.push_back(ui::button("new", "New Workspace", {lifetime.token(), [this] {
                                                             if (newWorkspace) {
                                                               newWorkspace();
                                                             }
                                                           }}));
    children.push_back(ui::button("rename", "Rename\u2026", {lifetime.token(), [this] {
                                                               if (renameWorkspace) {
                                                                 renameWorkspace();
                                                               }
                                                             }}));
    // The last workspace cannot be deleted, since every window must be in one.
    children.push_back(ui::button("delete", "Delete Workspace",
                                  {lifetime.token(),
                                   [this] {
                                     if (deleteWorkspace) {
                                       deleteWorkspace();
                                     }
                                   }},
                                  workspaces.size() > 1));
    children.push_back(ui::button("reset", "Reset Arrangement", {lifetime.token(), [this] {
                                                                   if (resetWorkspace) {
                                                                     resetWorkspace();
                                                                   }
                                                                 }}));
    for (auto &child : children) {
      child.width = kWorkspacesWidth - 2 * kPadding;
    }
    return ui::column("workspaces", std::move(children));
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
    return ui::column("rename", {ui::field("name", "Workspace name", draft.bind(), true),
                                 ui::row("buttons", {ui::spacer("before"), std::move(renaming),
                                                     std::move(cancel)})});
  }

  // Each surface's preferred size in logical units. The framework measures heights and divides
  // widths, but does not decide how large a window holding a column should be. Each is laid out
  // with kPadding on every side: 22-unit buttons and the brightness surface's 18-unit label, 4
  // apart. The dialog's title is in the caption the compositor draws around it.
  static constexpr float kPadding = 8;
  static constexpr float kMenuWidth = 160;
  static constexpr float kMenuHeight = 2 * kPadding + 2 * 22 + 4;
  static constexpr float kDialogWidth = 260;
  static constexpr float kDialogHeight = 2 * kPadding + 3 * 22 + 2 * 4;

  // The brightness surface: wide enough for "100%" between the gaps either side of it, and a
  // 131-unit slider, whose thumb then
  // travels 120 units, below the 18-unit percentage.
  static constexpr float kSliderHeight = 131;
  static constexpr float kBrightnessWidth = 60;
  static constexpr float kBrightnessHeight = 2 * kPadding + 18 + 4 + kSliderHeight;

  // The workspace menu: a 22-unit button per workspace and four for the actions, 4 apart.
  static constexpr float kWorkspacesWidth = 180;
  static float workspacesHeight(size_t count) {
    auto buttons = static_cast<float>(count + 4);
    return 2 * kPadding + buttons * 22 + (buttons - 1) * 4;
  }

  // The rename dialog: the field over a row of buttons.
  static constexpr float kRenameWidth = 260;
  static constexpr float kRenameHeight = 2 * kPadding + 22 + 4 + 22;

private:
  // Each action spans the surface, as a menu's items do, rather than being as wide as its label.
  std::vector<ui::Element> actions(bool cancellable, float surface) {
    std::vector<ui::Element> children;
    children.push_back(ui::button("shutdown", "Shut Down", {lifetime.token(), [this] {
                                                              if (shutdown) {
                                                                shutdown();
                                                              }
                                                            }}));
    children.push_back(ui::button("restart", "Restart", {lifetime.token(), [this] {
                                                           if (restart) {
                                                             restart();
                                                           }
                                                         }}));
    // Cancel is the power-button dialog's default, so Enter pressed without looking stops nothing.
    if (cancellable) {
      children.push_back(ui::defaultButton("cancel", "Cancel", {lifetime.token(), [this] {
                                                                  if (dismiss) {
                                                                    dismiss();
                                                                  }
                                                                }}));
    }

    for (auto &child : children) {
      child.width = surface - 2 * kPadding;
    }
    return children;
  }
};
} // namespace desktop::shell
