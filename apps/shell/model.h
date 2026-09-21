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
  ui::State<bool> charging{false};
  ui::Lifetime lifetime;

  std::function<void(std::string)> launch;
  std::function<void()> menu;
  std::function<void()> shutdown;
  std::function<void()> restart;
  std::function<void()> dismiss;

  // What the power service last said. False until it has answered, which is what keeps the battery
  // out of the bar on a machine with none -- and on one that has not been asked yet.
  bool battery = false;
  power::Battery reading;

  void submit() {
    if (name.get().empty() || !launch) {
      return;
    }
    auto submitted = name.get();
    name.set("");
    launch(std::move(submitted));
  }

  // The battery's charge as a fraction, or a negative number for a reading the firmware would not
  // give. **255 percent is not empty** -- see services/power/power.capnp.
  float charge() const {
    return (reading.percent > 100) ? -1.0f : (static_cast<float>(reading.percent) / 100.0f);
  }

  // What the battery icon says when the pointer is on it. Not drawn -- an icon is a picture because
  // there is no room for the words -- but it is what the element is called.
  std::string batteryName() const {
    if (reading.percent > 100) {
      return "Battery: no reading";
    }

    return "Battery: " + std::to_string(reading.percent) + "%" +
           (reading.charging ? ", charging" : "");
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
    auto launcher = ui::button("launch", "Launch", {lifetime.token(), [this] { submit(); }},
                               !name.get().empty());
    launcher.width = 80;

    auto field = ui::field("app", "App name", name.bind(), true);
    field.width = 260;

    auto time = ui::label("clock", clockNow());
    time.width = 48;

    std::vector<ui::Element> children;
    children.push_back(std::move(field));
    children.push_back(std::move(launcher));

    // Everything after this is against the right edge, because a row shares what is left over among
    // the children whose width is zero and this is the only one.
    children.push_back(ui::spacer("gap"));
    children.push_back(std::move(time));

    // Absent rather than empty on a machine with no battery, which both the machines this builds
    // for are. See services/power.md.
    if (battery) {
      auto level = ui::icon("battery", ui::Icon::Battery, batteryName(), {}, charge());
      level.checked = charging.bind();
      children.push_back(std::move(level));
    }

    children.push_back(ui::icon("power", ui::Icon::Power, "Power", {lifetime.token(), [this] {
                                                                      if (menu) {
                                                                        menu();
                                                                      }
                                                                    }}));

    return ui::row("bar", std::move(children));
  }

  // The menu the power icon opens: the two things that can be done, one under the other.
  ui::Element menuView() { return ui::column("menu", actions(false)); }

  // And the dialog the power button raises, which is the same two with a way out. A press of the
  // machine's own button is a question rather than an instruction -- somebody may have leant on it.
  ui::Element dialogView() {
    std::vector<ui::Element> children;
    children.push_back(ui::label("asked", "The power button was pressed."));
    for (auto &action : actions(true)) {
      children.push_back(std::move(action));
    }

    return ui::column("dialog", std::move(children));
  }

  // How wide and tall each surface wants to be, in logical units. The framework measures heights
  // and shares widths; what it does not do is say how large a window holding a column should be.
  static constexpr float kMenuWidth = 160;
  static constexpr float kMenuHeight = 88;
  static constexpr float kDialogWidth = 260;
  static constexpr float kDialogHeight = 160;

private:
  std::vector<ui::Element> actions(bool cancellable) {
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
    if (cancellable) {
      children.push_back(ui::button("cancel", "Cancel", {lifetime.token(), [this] {
                                                           if (dismiss) {
                                                             dismiss();
                                                           }
                                                         }}));
    }

    return children;
  }
};
} // namespace desktop::shell
