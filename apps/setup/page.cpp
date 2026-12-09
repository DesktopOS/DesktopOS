/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Setup's pages share
 *   Desktop Applications
 **********************************************************/
#include "page.h"

#include <algorithm>
#include <base/username.h>
#include <string_view>
#include <utility>

namespace desktop::setup::app {
namespace {

// The style's heights and spacing (library/ui/style.md).
constexpr float kMargin = 8;
constexpr float kPartGap = 8;
constexpr float kRowGap = 4;
constexpr float kTextHeight = 18;
constexpr float kControlHeight = 22;
} // namespace

std::string titleOf(const Disk &disk) {
  if (!disk.model.empty()) {
    return disk.model;
  }
  switch (disk.medium) {
  case ::Medium::MEMORY:
    return mediumName(disk.medium);
  case ::Medium::UNKNOWN:
    return "Disk";
  default:
    return mediumName(disk.medium) + std::string(" disk");
  }
}

std::string titleOf(const Partition &partition) {
  if (partition.mount && !partition.mount->label.empty()) {
    return partition.mount->label;
  }
  return partition.label.empty() ? "No name" : partition.label;
}

void wipe(std::string &secret) { std::fill(secret.begin(), secret.end(), '\0'); }

std::string capitalized(std::string text) {
  if (!text.empty() && (text[0] >= 'a') && (text[0] <= 'z')) {
    text[0] = static_cast<char>(text[0] - ('a' - 'A'));
  }
  return text;
}

std::string sentence(std::string text) {
  if (text.empty()) {
    return text;
  }
  if (text.starts_with("block/")) {
    return "Disk " + text + ".";
  }
  if (text.starts_with("volume/")) {
    return "Partition " + text + ".";
  }
  return capitalized(std::move(text)) + ".";
}

ui::Element userNameField(ui::State<std::string> &name) {
  auto field = ui::field("text", "Such as alex", name.bind(),
                         {.compact = true, .maxLength = base::kUserNameSize});
  field.tooltip = "Also the volume's label. Programs such as ssh use it as your name.";
  return field;
}

void VolumeForm::clear() {
  label.set("");
  user_.set(false);
  encrypt_.set(false);
  password_.set("");
  again_.set("");
}

std::vector<ui::Element> VolumeForm::rows(Kind kind, bool asks) {
  std::vector<ui::Element> rows;
  if (user(kind, asks)) {
    rows.push_back(
        ui::labelled("label", ui::label("caption", "User name"), {userNameField(label)}));
  } else {
    auto limit = (kind == Kind::kFat) ? kFatLabelSize : kDesktopLabelSize;
    rows.push_back(ui::labelled(
        "label", ui::label("caption", "Label"),
        {ui::field("text", "None", label.bind(), {.compact = true, .maxLength = limit})}));
  }
  if (kind == Kind::kFat) {
    return rows;
  }
  if (asks) {
    auto user = ui::checkbox("user", "User volume", user_.bind());
    user.tooltip = "A volume that can hold your files as /User.";
    rows.push_back(ui::labelled("user-row", ui::label("caption", ""), {std::move(user)}));
  }
  rows.push_back(ui::labelled("encrypt-row", ui::label("caption", ""),
                              {ui::checkbox("encrypt", "Encrypt", encrypt_.bind())}));
  if (encrypt_.get()) {
    rows.push_back(ui::labelled(
        "password", ui::label("caption", "Password"),
        {ui::field("text", "Password", password_.bind(), {.compact = true, .secret = true})}));
    rows.push_back(ui::labelled(
        "again", ui::label("caption", "Again"),
        {ui::field("text", "Password again", again_.bind(), {.compact = true, .secret = true})}));
  }
  return rows;
}

bool VolumeForm::read(Kind kind, bool asks, NewVolume &into, std::string &wrong) const {
  FirstProblem problem;
  into.kind = kind;
  into.label = label.get();
  if ((user(kind, asks) && !canName(into.label, problem)) || !canLabel(kind, into.label, problem) ||
      !randomUuid(into.uuid)) {
    wrong =
        problem.text.empty() ? "Could not generate an identifier for it." : sentence(problem.text);
    return false;
  }
  if (kind == Kind::kFat) {
    return true;
  }
  into.user = user(kind, asks);
  if (encrypt_.get()) {
    if (password_.get().empty()) {
      wrong = "An encrypted volume needs a password.";
      return false;
    }
    if (password_.get() != again_.get()) {
      wrong = "The passwords do not match.";
      return false;
    }
    into.password = password_.get();
  }
  return true;
}

void Sheet::add(ui::Element part, float height) {
  height_ += height + (parts_.empty() ? 0 : kPartGap);
  parts_.push_back(std::move(part));
}

void Sheet::say(std::string text, ui::LabelStyle style) {
  size_t lines = 1;
  if (const auto *faces = fonts_.current()) {
    lines = ui::wrapLines(text, width_ - 2 * kMargin, [&](std::string_view part) {
              return faces->measure(part, style);
            }).size();
  }
  add(ui::paragraph("text" + std::to_string(parts_.size()), std::move(text), style),
      static_cast<float>(lines) * (kTextHeight + fonts_.growth()));
}

void Sheet::option(ui::Element checkbox) {
  add(std::move(checkbox), kTextHeight + fonts_.growth());
}

void Sheet::fields(std::vector<ui::Element> rows) {
  float height = 0;
  for (const auto &row : rows) {
    auto checked = !row.children.empty() && (row.children.back().role() == ui::Role::Checkbox);
    height += (checked ? kTextHeight : kControlHeight) + fonts_.growth() + (height ? kRowGap : 0);
  }
  add(ui::grid("fields", std::move(rows)), height);
}

void Sheet::answer(std::vector<ui::Element> buttons) {
  buttons.insert(buttons.begin(), ui::spacer("gap"));
  add(ui::row("answer", std::move(buttons)), kControlHeight + fonts_.growth());
}

ui::Popup Sheet::dialog(ui::Id id, std::string title, ui::Action dismissed) {
  ui::Size size{width_, height_ + 2 * kMargin};
  auto made = ui::dialog(std::move(id), std::move(title),
                         ui::column("sheet", std::move(parts_), {.gap = kPartGap}), size.width,
                         size.height, std::move(dismissed));
  made.fit = [size](const ui::Room &) { return size; };
  made.focus = true;
  made.escape = true;
  return made;
}
} // namespace desktop::setup::app
