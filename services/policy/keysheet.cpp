/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Key sheets
 *   Desktop Policy Service
 **********************************************************/
#include "keysheet.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <base/log.h>
#include <keyboard.capnp.h>
#include <utility>

namespace desktop::policy {
namespace {

// The sheet's width and the room its parts take, in logical units, as the review sheet's.
constexpr uint32_t kWidth = 460;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kLine = 18;
constexpr uint32_t kHeading = 18;
constexpr uint32_t kButtons = 22;
constexpr uint32_t kGap = 4;

// What an opened application's private /tmp is named after; see openedView in
// services/loader/manifest.cpp.
constexpr std::string_view kApplicationSandbox = "app-";

// How the key agent names a password, rather than a key, to useKey.
constexpr std::string_view kPassword = "password:";

std::string leafOf(std::string_view path) {
  auto slash = path.rfind('/');
  return std::string((slash == std::string_view::npos) ? path : path.substr(slash + 1));
}
} // namespace

std::string askerOf(std::string_view sandbox, std::string_view application) {
  if (sandbox.empty()) {
    return leafOf(application);
  }
  if (sandbox.starts_with(kApplicationSandbox)) {
    return std::string(sandbox.substr(kApplicationSandbox.size()));
  }
  return "the sandbox " + std::string(sandbox);
}

std::string keyText(std::string_view key, std::string_view name) {
  if (key.starts_with("ssh:")) {
    return "your SSH key “" + std::string(name) + "”";
  }
  if (key.starts_with(kPassword)) {
    return "your password as " + std::string(name);
  }
  return "your key “" + std::string(name) + "”";
}

KeySheet::KeySheet(base::Executor &executor, Look &look, KeyUse use)
    : look_(look), use_(std::move(use)), waiters_(executor),
      host(
          executor, [this] { return view(); }, look.fonts, look.pictures,
          look.appearance.current().colors, hostOptions()) {}

ui::WindowHost::Options KeySheet::hostOptions() {
  ui::WindowHost::Options options;
  options.name = "key sheet";
  options.padding = kPadding;
  // Only the person may answer, as for the review sheet.
  options.automation = false;
  // Escape refuses this use and keeps no answer, as closing the window does.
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

std::string KeySheet::title() const {
  auto asker = askerOf(use_.sandbox, use_.application);
  if (use_.key.starts_with(kPassword)) {
    return "Give " + asker + " your password?";
  }
  return "Allow " + asker +
         (use_.key.starts_with("ssh:") ? " to use your SSH key?" : " to use your key?");
}

std::string KeySheet::introduction() const {
  auto key = keyText(use_.key, use_.name);
  auto asker = askerOf(use_.sandbox, use_.application);
  // Programs in a sandbox, or one program: an opened application or one in no sandbox.
  auto many = !use_.sandbox.empty() && !use_.sandbox.starts_with(kApplicationSandbox);
  auto asks = many ? "Programs in " + asker + " ask " : asker + " asks ";
  if (use_.every) {
    return asks + "to use " + key +
           ", which you chose to confirm each time it is used. Allowing "
           "it lets this one use go ahead.";
  }
  // A password is given to the program, which has to send it; a key only signs for it.
  if (use_.key.starts_with(kPassword)) {
    return asks + "for " + key +
           (many ? ". If you give it, they are given it whenever they ask, and can send it "
                   "anywhere they can reach, until you take it back in Settings, on the Privacy "
                   "page."
                 : ". If you give it, it is given it whenever it asks, and can send it anywhere it "
                   "can reach, until you take it back in Settings, on the Privacy page.");
  }
  return asks + "to use " + key +
         (many ? ". They never see the key itself, but if you allow it, they can use it whenever "
                 "they run, until you take it back in Settings, on the Privacy page."
               : ". It never sees the key itself, but if you allow it, it can use the key whenever "
                 "it runs, until you take it back in Settings, on the Privacy page.");
}

ui::Element KeySheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", title(), ui::LabelStyle::Heading));
  rows.push_back(ui::paragraph("introduction", introduction()));
  rows.push_back(ui::label("asker", "Asked by " + use_.application, ui::LabelStyle::Secondary));
  // No default button, as on the review sheet: a key meant for another window must not answer it.
  rows.push_back(ui::row(
      "answer",
      {ui::spacer("gap"),
       ui::button("decline", "Don't Allow", {lifetime_.token(), [this] { finish(false); }}),
       ui::button("allow",
                  use_.every ? "Allow Once" : (use_.key.starts_with(kPassword) ? "Give" : "Allow"),
                  {lifetime_.token(), [this] { finish(true); }})}));
  return ui::column("sheet", std::move(rows));
}

uint32_t KeySheet::height() const {
  // Each line and row as tall as the text makes it.
  auto growth = look_.growth();
  auto line = kLine + growth;
  return 2 * kPadding + kHeading + growth + line * look_.lines(introduction()) + line + kButtons +
         growth + 4 * kGap;
}

base::Async<std::optional<bool>> KeySheet::run(bool &shown) {
  shown = false;
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  if (!look_.opened || !co_await host.window().open("Use your key", window::Role::kTrusted)) {
    base::logWarning("The key sheet for %s could not be shown.", use_.application.c_str());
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

void KeySheet::finish(std::optional<bool> answer) {
  if (done_) {
    return;
  }
  done_ = true;
  answer_ = answer;
  waiters_.notify();
}
} // namespace desktop::policy
