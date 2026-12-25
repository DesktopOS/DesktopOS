/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bar items
 *   Desktop Shell
 **********************************************************/
#pragma once
#include "bar.h"
#include "notice.h"
#include <algorithm>
#include <bar/item.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <ui/controls.h>
#include <utility>
#include <vector>

// The items services publish on the bar (library/bar/README.md), as the Shell draws them: each
// item's icon, and the menu, slider or dialog it opens. Nothing here talks to the services, so the
// views are tested on the build machine. See apps/shell/README.md#bar-items.
namespace desktop::shell {

// One item the Shell follows: what its service last reported, and what its popup's controls show,
// which differ from that while the Shell's own changes are being sent.
struct Item {
  explicit Item(std::string service) : service(std::move(service)) {}
  virtual ~Item() = default;

  Item(const Item &) = delete;
  Item &operator=(const Item &) = delete;

  // Its service's name, which is also its icon's key on the bar; for an application's item, a key
  // made from the application.
  std::string service;
  // For an item an application put on the bar, the application as the Loader names it, the name
  // its menus are headed with, and the directory of its bundle, whose icon set its picture is from,
  // or none for a program that is not a bundle's; empty for a service's item. See
  // library/bar/README.md#items-of-applications.
  std::string application;
  std::string label;
  std::string bundle;
  // The session of the program that put an application's item there, which may bring a window
  // forward once a person chooses one of its actions; zero for a service's item.
  uint64_t session = 0;
  bar::State state;
  // Whether the service has answered; until it has, the item is not on the bar.
  bool reported = false;
  // Whether its program may interrupt a person: its manifest declares `windows:interrupt`, or for
  // an application, it was given it.
  bool interrupts = false;
  // When its status began, on the monotonic clock in microseconds.
  uint64_t since = 0;

  // What the slider, the toggles below it and the choices below them are bound to.
  ui::State<float> level{0};
  std::map<std::string, std::unique_ptr<ui::State<bool>>> toggles;
  ui::State<std::string> chosen{""};

  // The changes waiting to be sent, whether a task is sending them, and the toggles changed since
  // it began, and whether the choice did, whose reported values are behind what the person chose.
  std::optional<double> unsentLevel;
  std::vector<std::pair<std::string, bool>> unsentToggles;
  std::optional<std::string> unsentChoice;
  bool sending = false;
  std::set<std::string> touched;
  bool choiceTouched = false;

  ui::State<bool> &toggle(const std::string &identifier) {
    auto &held = toggles[identifier];
    if (!held) {
      held = std::make_unique<ui::State<bool>>(false);
    }
    return *held;
  }

  // Takes what the service reported at `now`. True if the item announced since it last reported,
  // which shows its notice; the first report never does.
  bool receive(bar::State next, uint64_t now = 0) {
    auto announced = reported && next.announced != state.announced;
    if (next.status.state != state.status.state) {
      since = now;
    }
    state = std::move(next);
    reported = true;
    if (!sending) {
      level.set(static_cast<float>(state.level.value));
    }
    for (const auto &each : state.level.toggles) {
      if (!sending || !touched.contains(each.identifier)) {
        toggle(each.identifier).set(each.on);
      }
    }
    if (!sending || !choiceTouched) {
      chosen.set(state.level.chosen);
    }
    return announced && state.shown;
  }

  // Whether the item is on the bar.
  bool shown() const { return reported && state.shown; }

  // What the order and the hidden items name it by: its service, or its application.
  const std::string &named() const { return application.empty() ? service : application; }
};

// The Shell's own entries in an application's menus, whose identifiers start with kShellEntry. An
// application's own entries named so are dropped, so that choosing one never reaches it.
inline constexpr std::string_view kShellEntry = "#shell:";
inline constexpr std::string_view kHideEntry = "#shell:hide";

// What the bar shows of what an application's item reported, so that it cannot pass for the
// system's (library/bar/README.md#items-of-applications): a picture of its bundle's icon set, which
// `icon.name` names, or one it drew, never one of the bar's own pictures or a meter; each of its
// menus headed by
// `name`, with the first ending with Hide from the Bar; and no notice. Its status shows beside the
// application's name wherever it is shown, so it is kept.
inline bar::State forApplication(bar::State state, const std::string &name) {
  bar::Icon icon;
  icon.name = std::move(state.icon.name);
  icon.side = state.icon.side;
  icon.pixels = std::move(state.icon.pixels);
  state.icon = std::move(icon);
  state.notice = {};
  state.announced = 0;
  for (size_t index = 0; index < state.menus.size(); ++index) {
    auto &entries = state.menus[index].entries;
    std::erase_if(
        entries, [](const bar::Entry &entry) { return entry.identifier.starts_with(kShellEntry); });
    entries.insert(entries.begin(), bar::Entry::note(std::string(kShellEntry) + "name", name));
    if (index == 0) {
      entries.push_back(bar::Entry::separator(std::string(kShellEntry) + "rule"));
      entries.push_back(bar::Entry::action(std::string(kHideEntry), "Hide from the Bar"));
    }
  }
  return state;
}

// What the desktop shows of the status the item reported: nothing of one that breaks the rules, and
// a time-critical one as waiting unless the item's program may interrupt and a person lets it,
// which `allowed` says.
inline window::Status statusOf(const Item &item, bool allowed) {
  auto status = item.state.status;
  if (!item.shown() || window::problemOf(status) != window::StatusProblem::kNone) {
    return {};
  }
  if (status.state != window::StatusState::kWorking) {
    status.progress.reset();
  }
  if (status.state == window::StatusState::kCritical && !(item.interrupts && allowed)) {
    status.state = window::StatusState::kWaiting;
  }
  if (status.state != window::StatusState::kCritical) {
    status.kind = window::StatusKind::kOther;
    status.actions.clear();
  }
  return status;
}

// The order the bar shows items in: as `order` names them, then the rest by name.
inline std::vector<Item *> ordered(const std::vector<std::unique_ptr<Item>> &items,
                                   const std::vector<std::string> &order) {
  std::vector<Item *> sorted;
  for (const auto &item : items) {
    sorted.push_back(item.get());
  }
  auto rank = [&](const Item *item) {
    auto found = std::ranges::find(order, item->named());
    return static_cast<size_t>(found - order.begin());
  };
  std::ranges::sort(sorted, [&](const Item *left, const Item *right) {
    auto first = rank(left);
    auto second = rank(right);
    return first != second ? first < second : left->named() < right->named();
  });
  return sorted;
}

inline ui::Icon glyphOf(bar::Picture picture) {
  switch (picture) {
  case bar::Picture::None:
    return ui::Icon::None;
  case bar::Picture::Battery:
    return ui::Icon::Battery;
  case bar::Picture::Brightness:
    return ui::Icon::Brightness;
  case bar::Picture::Volume:
    return ui::Icon::Volume;
  case bar::Picture::VolumeMuted:
    return ui::Icon::VolumeMuted;
  case bar::Picture::Wireless:
    return ui::Icon::Wireless;
  case bar::Picture::WirelessOff:
    return ui::Icon::WirelessOff;
  case bar::Picture::WirelessJoining:
    return ui::Icon::WirelessJoining;
  case bar::Picture::Power:
    return ui::Icon::Power;
  case bar::Picture::Bluetooth:
    return ui::Icon::Bluetooth;
  case bar::Picture::BluetoothOff:
    return ui::Icon::BluetoothOff;
  case bar::Picture::Processor:
    return ui::Icon::Processor;
  case bar::Picture::Memory:
    return ui::Icon::Memory;
  case bar::Picture::Gpu:
    return ui::Icon::Gpu;
  case bar::Picture::Camera:
    return ui::Icon::Camera;
  case bar::Picture::Microphone:
    return ui::Icon::Microphone;
  case bar::Picture::MicrophoneMuted:
    return ui::Icon::MicrophoneMuted;
  }
  return ui::Icon::None;
}

inline ui::Supply supplyOf(bar::Supply supply) {
  switch (supply) {
  case bar::Supply::Battery:
    return ui::Supply::Battery;
  case bar::Supply::Charging:
    return ui::Supply::Charging;
  case bar::Supply::Mains:
    return ui::Supply::Mains;
  }
  return ui::Supply::Battery;
}

// The item's icon on the bar, keyed by its service, which `pressed` answers unless the item is a
// reading. A picture of an icon set, as every application's item has, is drawn from `picture`,
// which the caller found, or as the generic application picture without one. The tooltip starts
// with `line`, what its status says, unless it says so itself.
inline ui::Element itemIcon(const Item &item, ui::Action pressed,
                            std::shared_ptr<const drawing::Icon> picture = nullptr,
                            const std::string &line = {}) {
  const auto &state = item.state;
  if (state.popup == bar::Popup::None) {
    pressed = {};
  }
  ui::Element element;
  if (!state.icon.set.empty() || !item.application.empty()) {
    element = controls::application(item.service, state.name, std::move(picture), false,
                                    std::move(pressed));
  } else if (state.icon.graphed) {
    // A meter: its picture and a graph of its readings, which the tooltip reads out.
    element = ui::graphIcon(item.service, glyphOf(state.icon.picture), state.name,
                            state.icon.history, state.tooltip, std::move(pressed));
  } else {
    element = ui::icon(item.service, glyphOf(state.icon.picture), state.name, std::move(pressed),
                       state.icon.value, supplyOf(state.icon.supply));
  }
  element.tooltip = state.tooltip.contains(line) ? state.tooltip : line + "\n" + state.tooltip;
  return element;
}

// Where the mark of an item's status goes on its icon, given its bounds: over the lower right
// corner of the picture.
inline ui::Rect itemMark(ui::Rect icon) {
  constexpr float kMark = 10;
  auto bottom = std::floor(icon.y + icon.height / 2) + 11;
  return {icon.x + icon.width - kMark, bottom - kMark, kMark, kMark};
}

// One of the item's menus: its entries, each choosing through `chosen`.
inline ui::Element menuView(const bar::Menu &menu, std::weak_ptr<bool> owner,
                            std::function<void(const bar::Entry &)> chosen, ui::Action dismiss) {
  std::vector<ui::Element> rows;
  for (const auto &entry : menu.entries) {
    auto key = keyOf(entry.identifier);
    if (entry.kind == bar::Entry::Kind::Separator) {
      rows.push_back(ui::separator(std::move(key)));
      continue;
    }
    auto mark = entry.mark == bar::Mark::Check   ? ui::MenuMark::Check
                : entry.mark == bar::Mark::Radio ? ui::MenuMark::Radio
                                                 : ui::MenuMark::None;
    rows.push_back(ui::menuItem(std::move(key), entry.label,
                                {owner,
                                 [chosen, entry] {
                                   if (chosen) {
                                     chosen(entry);
                                   }
                                 }},
                                entry.enabled, mark, entry.detail));
  }
  return ui::menu(keyOf(menu.identifier), std::move(rows), std::move(dismiss));
}

// The size a menu opens at: its rows, or the room it asks for, held below kMenuHeight, which it
// scrolls past. Its rows grow with the text by `growth` (Tree::textGrowth).
inline constexpr float kMenuMinimumWidth = 160;
inline constexpr float kMenuMaximumWidth = 480;
inline constexpr float kMenuHeight = 360;

inline std::pair<float, float> menuSize(const bar::Menu &menu, const ui::Element &content,
                                        const std::function<float(std::string_view)> &measure,
                                        float growth) {
  auto width = std::max(static_cast<float>(menu.width), ui::menuWidth(content, measure));
  auto height = std::max(ui::menuHeight(content, growth),
                         2 * ui::MenuMetrics::kInset +
                             static_cast<float>(menu.rows) * (ui::MenuMetrics::kRow + growth));
  return {std::clamp(width, kMenuMinimumWidth, kMenuMaximumWidth), std::min(height, kMenuHeight)};
}

// A level's value as its slider's surface writes it, with its unit: whole numbers for a level
// that moves in whole steps.
inline std::string levelText(double value, const bar::Level &level) {
  char text[32];
  if (level.step >= 1) {
    std::snprintf(text, sizeof(text), "%ld", std::lround(value));
  } else {
    std::snprintf(text, sizeof(text), "%.2g", value);
  }
  return text + level.unit;
}

// A level's surface: its value over a vertical slider, which the arrow keys and the wheel move a
// step and Page Up and Down a page, its toggles centered below it, and below them its choices'
// heading and radio buttons at the left. Surfaces use kPadding on every side, the value's 18-unit
// label sits 4 above the slider, and every row below it is 18 units, 4 below the one before; the
// label and the rows grow with the text.
inline constexpr float kPadding = 8;
inline constexpr float kSliderHeight = 131;
inline constexpr float kLevelWidth = 60;
inline constexpr float kLevelHeight = 2 * kPadding + 18 + 4 + kSliderHeight;
inline constexpr float kLevelRow = 4 + 18;

inline ui::Element levelView(Item &item, std::weak_ptr<bool> owner, std::function<void()> moved,
                             std::function<void(std::string)> toggled, std::function<void()> chose,
                             const std::function<float(std::string_view)> &measure) {
  const auto &level = item.state.level;
  auto value = levelText(item.level.get(), level);
  auto width = measure ? std::ceil(measure(value)) : 0.0f;
  auto shown = ui::label("value", std::move(value));
  shown.width = width;
  auto slider =
      ui::slider("level", level.name, item.level.bind(), static_cast<float>(level.minimum),
                 static_cast<float>(level.maximum), static_cast<float>(level.step),
                 static_cast<float>(level.page), {owner, std::move(moved)},
                 ui::Orientation::Vertical, ui::SliderWheel::Step);
  slider.height = kSliderHeight;
  // Spacers either side center the value once it has a width.
  std::vector<ui::Element> children{
      ui::row("reading", {ui::spacer("before"), std::move(shown), ui::spacer("after")}),
      std::move(slider)};
  for (const auto &each : level.toggles) {
    auto box = ui::checkbox(keyOf(each.identifier), each.label, item.toggle(each.identifier).bind(),
                            {owner, [toggled, identifier = each.identifier] {
                               if (toggled) {
                                 toggled(identifier);
                               }
                             }});
    box.enabled = each.enabled;
    // No gaps beside the spacers, so the check box needs no more width than levelSize gives it.
    children.push_back(ui::row("toggle-" + keyOf(each.identifier),
                               {ui::spacer("before"), std::move(box), ui::spacer("after")},
                               {.gap = 0}));
  }
  if (!level.choices.empty()) {
    children.push_back(ui::label("choices", level.choicesName));
    for (const auto &each : level.choices) {
      auto button = ui::radioButton(keyOf(each.identifier), each.label, each.identifier,
                                    item.chosen.bind(), {owner, [chose] {
                                                           if (chose) {
                                                             chose();
                                                           }
                                                         }});
      button.enabled = each.enabled;
      children.push_back(ui::row("choice-" + keyOf(each.identifier),
                                 {std::move(button), ui::spacer("after")}, {.gap = 0}));
    }
  }
  return ui::column(keyOf(item.service), std::move(children));
}

// Wide enough for the value at its widest, each toggle's and choice's 22 units of box and gap
// before its label, and the choices' heading, and tall enough for each of their rows, which grow
// with the text by `growth`.
inline std::pair<float, float> levelSize(const bar::Level &level,
                                         const std::function<float(std::string_view)> &measure,
                                         float growth) {
  auto width = kLevelWidth;
  if (measure) {
    width = std::max(width, std::ceil(measure(levelText(level.maximum, level))) + 2 * kPadding);
    for (const auto &each : level.toggles) {
      width = std::max(width, std::ceil(measure(each.label)) + 22 + 2 * kPadding);
    }
    if (!level.choices.empty()) {
      width = std::max(width, std::ceil(measure(level.choicesName)) + 2 * kPadding);
    }
    for (const auto &each : level.choices) {
      width = std::max(width, std::ceil(measure(each.label)) + 22 + 2 * kPadding);
    }
  }
  auto rows = level.toggles.size() + (level.choices.empty() ? 0 : 1 + level.choices.size());
  return {width, kLevelHeight + growth + static_cast<float>(rows) * (kLevelRow + growth)};
}

// A dialog an item gave, and what its fields hold while it is shown.
struct FormState {
  std::string service;
  bar::Form form;
  std::map<std::string, std::unique_ptr<ui::State<std::string>>> texts;
  std::map<std::string, std::unique_ptr<ui::State<bool>>> checks;
  // Whether a submission is being answered.
  bool busy = false;

  // Shows `next`, its fields holding what it gives them.
  void reset(std::string from, bar::Form next) {
    clear();
    service = std::move(from);
    form = std::move(next);
    texts.clear();
    checks.clear();
    busy = false;
    for (const auto &field : form.fields) {
      if (field.kind == bar::Field::Kind::Text) {
        texts[field.identifier] = std::make_unique<ui::State<std::string>>(field.text);
      } else if (field.kind == bar::Field::Kind::Check) {
        checks[field.identifier] = std::make_unique<ui::State<bool>>(field.check);
      }
    }
  }

  // Empties every field, a secret one's included, before the dialog's tree lets go of its history.
  void clear() {
    for (auto &[identifier, text] : texts) {
      text->set("");
    }
    for (auto &field : form.fields) {
      std::ranges::fill(field.text, '\0');
      field.text.clear();
    }
  }

  // Disabled while a submission is answered, or while the check box it depends on is on.
  bool disabled(const bar::Field &field) const {
    if (busy) {
      return true;
    }
    auto check = checks.find(field.unless);
    return !field.unless.empty() && check != checks.end() && check->second->get();
  }

  // Whether every enabled text field holds as much as it needs, and no more than it allows.
  bool valid() const {
    if (busy) {
      return false;
    }
    return std::ranges::all_of(form.fields, [&](const bar::Field &field) {
      if (field.kind != bar::Field::Kind::Text || disabled(field)) {
        return true;
      }
      auto size = texts.at(field.identifier)->get().size();
      return size >= field.minimum && size <= field.maximum;
    });
  }

  // What submitting sends: each field's value, and nothing in a disabled text field.
  std::vector<bar::Value> values() const {
    std::vector<bar::Value> values;
    for (const auto &field : form.fields) {
      if (field.kind == bar::Field::Kind::Text) {
        values.push_back(
            {field.identifier, true, disabled(field) ? "" : texts.at(field.identifier)->get()});
      } else if (field.kind == bar::Field::Kind::Check) {
        values.push_back({field.identifier, false, {}, checks.at(field.identifier)->get()});
      }
    }
    return values;
  }
};

// The dialog: its fields in order, a line saying what is happening or why the last submission
// failed, and the submitting button, the default, so Enter in a field submits, and Cancel; or for a
// form with nothing to submit, a message, only Close.
inline ui::Element formView(FormState &state, std::weak_ptr<bool> owner,
                            std::function<void()> submit, std::function<void()> cancel,
                            std::function<void()> changed) {
  std::vector<ui::Element> rows;
  for (const auto &field : state.form.fields) {
    auto key = keyOf(field.identifier);
    ui::Element row;
    switch (field.kind) {
    case bar::Field::Kind::Note:
      row = ui::label(std::move(key), field.label);
      break;
    case bar::Field::Kind::Text:
      row = ui::field(std::move(key), field.label, state.texts.at(field.identifier)->bind(),
                      {.secret = field.secret, .maxLength = field.maximum});
      break;
    case bar::Field::Kind::Check:
      row = ui::checkbox(std::move(key), field.label, state.checks.at(field.identifier)->bind(),
                         {owner, changed});
      break;
    }
    row.enabled = !state.disabled(field);
    rows.push_back(std::move(row));
  }
  rows.push_back(ui::label("status", state.busy ? state.form.busy : state.form.message));
  if (state.form.submit.empty()) {
    rows.push_back(ui::row(
        "buttons", {ui::spacer("before"),
                    ui::defaultButton("close", "Close", {owner, std::move(cancel)}, true)}));
  } else {
    rows.push_back(ui::row(
        "buttons",
        {ui::spacer("before"),
         ui::defaultButton("submit", state.form.submit, {owner, std::move(submit)}, state.valid()),
         ui::button("cancel", "Cancel", {owner, std::move(cancel)})}));
  }
  return ui::column("form", std::move(rows));
}

// A dialog's width, and the height its rows take at it, laid out as the dialog lays them out.
inline constexpr float kFormWidth = 400;

inline float formHeight(const ui::Element &content,
                        const std::function<float(std::string_view)> &measure, float growth) {
  ui::Tree tree;
  tree.measure(measure);
  tree.textGrowth(growth);
  tree.update(content);
  tree.layout(kFormWidth, 1000, kPadding);
  const auto *buttons = tree.find("buttons");
  return buttons ? std::ceil(buttons->bounds.y + buttons->bounds.height + kPadding) : 160;
}

// What the item's notice shows: its icon's picture, a meter, and its text. A picture of an icon set
// is drawn from `picture`, as the bar draws it.
inline ui::Element noticeView(const Item &item,
                              const std::function<float(std::string_view)> &measure,
                              std::shared_ptr<const drawing::Icon> picture = nullptr) {
  const auto &notice = item.state.notice;
  auto glyph = item.state.icon.set.empty()
                   ? ui::icon("glyph", glyphOf(item.state.icon.picture), item.state.name)
                   : controls::application("glyph", item.state.name, std::move(picture), false, {});

  // At least as wide as a percentage at its widest, so the meter keeps its length as it changes.
  auto text = ui::label("text", notice.text);
  text.width = measure ? std::ceil(std::max(measure(notice.text), measure("100%"))) : 40.0f;
  return ui::row("notice",
                 {std::move(glyph),
                  notice::meter("meter", std::clamp(notice.meter, 0.0f, 1.0f) * 100),
                  std::move(text)},
                 {.gap = 10});
}

} // namespace desktop::shell
