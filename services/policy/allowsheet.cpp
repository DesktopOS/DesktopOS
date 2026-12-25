/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sheets that ask to allow one thing
 *   Desktop Policy Service
 **********************************************************/
#include "allowsheet.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <base/log.h>
#include <keyboard.capnp.h>
#include <utility>

namespace desktop::policy {
namespace {

// The sheet's width and the room its parts take, in logical units, as the key sheet's.
constexpr uint32_t kWidth = 460;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kLine = 18;
constexpr uint32_t kHeading = 18;
constexpr uint32_t kCheckbox = 18;
constexpr uint32_t kButtons = 22;
constexpr uint32_t kGap = 4;
} // namespace

AllowSheet::AllowSheet(base::Executor &executor, Look &look, Request request)
    : look_(look), request_(std::move(request)), waiters_(executor),
      host(
          executor, [this] { return view(); }, look.fonts, look.pictures,
          look.appearance.current().colors, hostOptions()) {
  for (size_t index = 0; index < request_.choices.size(); ++index) {
    checked_.push_back(std::make_unique<ui::State<bool>>(true));
  }
}

std::vector<bool> AllowSheet::checked() const {
  std::vector<bool> answers;
  for (const auto &each : checked_) {
    answers.push_back(each->get());
  }
  return answers;
}

ui::WindowHost::Options AllowSheet::hostOptions() {
  ui::WindowHost::Options options;
  options.name = request_.name;
  options.padding = kPadding;
  // Only the person may answer, as for the review sheet.
  options.automation = false;
  // Escape refuses, as closing the window does.
  options.intercept = [this](const window::Event &event) {
    if ((event.kind == window::Input::kKey) &&
        (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
        (event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS))) {
      finish(std::nullopt);
      return true;
    }
    return false;
  };
  // The trusted window has no frame, so the sheet draws its own edge, as the review sheet does.
  options.decorate = [this](SkCanvas &canvas, ui::Faces &, const window::Configuration &) {
    const auto &colors = look_.appearance.current().colors;
    auto width = static_cast<float>(canvas.imageInfo().width());
    auto height = static_cast<float>(canvas.imageInfo().height());
    SkPaint paint;
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(1);
    paint.setColor(0xff000000 | colors.darkShadow);
    canvas.drawRect(SkRect::MakeLTRB(0.5f, 0.5f, width - 0.5f, height - 0.5f), paint);
    paint.setColor(0xff000000 | colors.highlight);
    canvas.drawRect(SkRect::MakeLTRB(1.5f, 1.5f, width - 1.5f, height - 1.5f), paint);
  };
  options.ended = [this](ui::WindowHost::End) { finish(std::nullopt); };
  return options;
}

ui::Element AllowSheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", request_.title, ui::LabelStyle::Heading));
  if (!request_.introduction.empty()) {
    rows.push_back(ui::paragraph("introduction", request_.introduction));
  }
  if (!request_.path.empty()) {
    rows.push_back(ui::label("path", request_.path, ui::LabelStyle::Secondary));
  }
  for (size_t index = 0; index < request_.changes.size(); ++index) {
    rows.push_back(ui::paragraph("change" + std::to_string(index), request_.changes[index]));
  }
  if (!request_.lead.empty()) {
    rows.push_back(ui::paragraph("lead", request_.lead));
  }
  for (size_t index = 0; index < request_.choices.size(); ++index) {
    const auto &choice = request_.choices[index];
    auto key = "choice" + std::to_string(index);
    rows.push_back(ui::checkbox(key, choice.text, checked_[index]->bind()));
    if (!choice.detail.empty()) {
      rows.push_back(ui::paragraph(key + "-detail", choice.detail, ui::LabelStyle::Secondary));
    }
  }
  if (!request_.footnote.empty()) {
    rows.push_back(ui::paragraph("footnote", request_.footnote, ui::LabelStyle::Secondary));
  }
  // No default button, as on the review sheet: a key meant for another window must not answer it.
  rows.push_back(ui::row(
      "answer",
      {ui::spacer("gap"),
       ui::button("decline", "Don't Allow", {lifetime_.token(), [this] { finish(false); }}),
       ui::button("allow", request_.allow, {lifetime_.token(), [this] { finish(true); }})}));
  return ui::column("sheet", std::move(rows));
}

uint32_t AllowSheet::height() const {
  // The title and the buttons, and whichever other rows there are, with a gap after each; each line
  // and row as tall as the text makes it.
  auto growth = look_.growth();
  auto line = kLine + growth;
  auto height = 2 * kPadding + kHeading + growth + kButtons + growth + 2 * kGap;
  for (const auto *text : {&request_.introduction, &request_.lead, &request_.footnote}) {
    height += text->empty() ? 0 : line * look_.lines(*text) + kGap;
  }
  height += request_.path.empty() ? 0 : line + kGap;
  for (const auto &change : request_.changes) {
    height += line * look_.lines(change) + kGap;
  }
  for (const auto &choice : request_.choices) {
    height += kCheckbox + growth + kGap;
    height += choice.detail.empty() ? 0 : line * look_.lines(choice.detail) + kGap;
  }
  return height;
}

base::Async<std::optional<bool>> AllowSheet::run(bool &shown) {
  shown = false;
  if (done_) {
    co_return answer_;
  }
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  if (!look_.opened ||
      !co_await host.window().open(request_.window.c_str(), window::Role::kTrusted)) {
    base::logWarning("The %s could not be shown.", request_.name.c_str());
    co_return std::nullopt;
  }
  co_await host.window().setSize(kWidth, height());
  if (host.start()) {
    shown = true;
    host.invalidate();
  } else {
    finish(std::nullopt);
  }
  while (!done_) {
    co_await waiters_;
  }

  lifetime_.cancel();
  co_await host.drain();
  host.close();
  co_return answer_;
}

void AllowSheet::finish(std::optional<bool> answer) {
  if (done_) {
    return;
  }
  done_ = true;
  answer_ = answer;
  waiters_.notify();
}
} // namespace desktop::policy
