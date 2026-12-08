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

std::string capitalized(std::string text) {
  if (!text.empty() && (text[0] >= 'a') && (text[0] <= 'z')) {
    text[0] = static_cast<char>(text[0] - ('a' - 'A'));
  }
  return text;
}

std::string sentence(std::string text) {
  return text.empty() ? text : capitalized(std::move(text)) + ".";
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
