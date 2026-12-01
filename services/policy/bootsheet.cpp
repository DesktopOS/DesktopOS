/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot file sheets
 *   Desktop Policy Service
 **********************************************************/
#include "bootsheet.h"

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
constexpr uint32_t kButtons = 22;
constexpr uint32_t kGap = 4;

std::string leafOf(std::string_view path) {
  auto slash = path.rfind('/');
  return std::string((slash == std::string_view::npos) ? path : path.substr(slash + 1));
}
} // namespace

BootSheet::BootSheet(base::Executor &executor, Look &look, BootFile file)
    : look_(look), file_(std::move(file)), waiters_(executor),
      host(
          executor, [this] { return view(); }, look.fonts, look.pictures,
          look.appearance.current().colors, hostOptions()) {}

ui::WindowHost::Options BootSheet::hostOptions() {
  ui::WindowHost::Options options;
  options.name = "boot file sheet";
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

std::string BootSheet::asker() const { return leafOf(file_.application); }

std::string BootSheet::leaf() const { return leafOf(file_.path); }

std::string BootSheet::title() const { return "Allow " + asker() + " to change " + leaf() + "?"; }

std::string BootSheet::introduction() const {
  return leaf() + " is on " + file_.volume +
         ", a partition this computer starts from. What is there runs before any of the system's "
         "protections, so a change can stop the computer starting or take it over. If you allow "
         "it, " +
         asker() + " can change this file until it quits.";
}

ui::Element BootSheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", title(), ui::LabelStyle::Heading));
  rows.push_back(ui::paragraph("introduction", introduction()));
  rows.push_back(ui::label("path", file_.path, ui::LabelStyle::Secondary));
  // No default button, as on the review sheet: a key meant for another window must not answer it.
  rows.push_back(
      ui::row("answer",
              {ui::spacer("gap"),
               ui::button("decline", "Don't Allow", {lifetime_.token(), [this] { finish(false); }}),
               ui::button("allow", "Allow", {lifetime_.token(), [this] { finish(true); }})}));
  return ui::column("sheet", std::move(rows));
}

uint32_t BootSheet::height() const {
  // Each line and row as tall as the text makes it.
  auto growth = look_.growth();
  auto line = kLine + growth;
  return 2 * kPadding + kHeading + growth + line * look_.lines(introduction()) + line + kButtons +
         growth + 4 * kGap;
}

base::Async<std::optional<bool>> BootSheet::run(bool &shown) {
  shown = false;
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  if (!look_.opened || !co_await host.window().open("Change a boot file", window::Role::kTrusted)) {
    base::logWarning("The boot file sheet for %s could not be shown.", file_.application.c_str());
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

void BootSheet::finish(std::optional<bool> answer) {
  if (done_) {
    return;
  }
  done_ = true;
  answer_ = answer;
  waiters_.notify();
}
} // namespace desktop::policy
