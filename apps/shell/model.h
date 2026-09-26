#pragma once
#include <base/power.h>
#include <ctime>
#include <string>
#include <ui/controls.h>

namespace desktop::shell {

// What the bar and the two power surfaces are made of.
//
// One class rather than three, because the three views share the state they are drawn from: what
// the power menu offers and what the dialog offers are the same two actions, and the battery the
// bar draws is the reading the shell last asked for.
class Model {
public:
  ui::State<std::string> name{""};
  ui::Lifetime lifetime;

  std::function<void(std::string)> launch;
  std::function<void()> menu;
  std::function<void()> shutdown;
  std::function<void()> restart;
  std::function<void()> dismiss;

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
    children.push_back(std::move(field));
    children.push_back(std::move(launcher));

    // Everything after this is at the right edge, since a row divides leftover width among
    // zero-width children and this is the only one.
    children.push_back(ui::spacer("gap"));
    children.push_back(std::move(time));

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

  // Each surface's preferred size in logical units. The framework measures heights and divides
  // widths, but does not decide how large a window holding a column should be. Both are laid out
  // with kPadding on every side: 22-unit buttons and an 18-unit label, 4 apart.
  static constexpr float kPadding = 8;
  static constexpr float kMenuWidth = 160;
  static constexpr float kMenuHeight = 2 * kPadding + 2 * 22 + 4;
  static constexpr float kDialogWidth = 260;
  static constexpr float kDialogHeight = 2 * kPadding + 18 + 3 * 22 + 3 * 4;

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
