/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pairing sheets
 *   Desktop Policy Service
 **********************************************************/
#include "pairingsheet.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <base/log.h>
#include <cstdio>
#include <keyboard.capnp.h>
#include <utility>

namespace desktop::policy {
namespace {

// The sheet's width and the room its parts take, in logical units, as the key sheet's.
constexpr uint32_t kWidth = 460;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kLine = 18;
constexpr uint32_t kHeading = 18;
constexpr uint32_t kDisplay = 36;
constexpr uint32_t kButtons = 22;
constexpr uint32_t kGap = 4;
} // namespace

std::string passkeyText(uint32_t passkey) {
  char digits[8];
  snprintf(digits, sizeof(digits), "%03u %03u", (passkey / 1000) % 1000, passkey % 1000);
  return digits;
}

PairingSheet::PairingSheet(base::Executor &executor, Look &look, PairingPrompt prompt)
    : look_(look), prompt_(std::move(prompt)), waiters_(executor),
      host(
          executor, [this] { return view(); }, look.fonts, look.pictures,
          look.appearance.current().colors, hostOptions()) {}

ui::WindowHost::Options PairingSheet::hostOptions() {
  ui::WindowHost::Options options;
  options.name = "pairing sheet";
  options.padding = kPadding;
  // Only the person may answer, as for the review sheet.
  options.automation = false;
  options.intercept = [this](const window::Event &event) {
    if ((event.kind == window::Input::kKey) &&
        (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
        (event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS))) {
      finish(false);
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
  options.ended = [this](ui::WindowHost::End) { finish(false); };
  return options;
}

std::string PairingSheet::title() const {
  return (prompt_.compare ? "Pair with “" : "Pairing with “") + prompt_.device +
         (prompt_.compare ? "”?" : "”");
}

std::string PairingSheet::introduction() const {
  if (prompt_.compare) {
    return "Check that " + prompt_.device + " shows this number:";
  }
  return "Type this number on " + prompt_.device + ", then press Return:";
}

std::string PairingSheet::footnote() const {
  if (prompt_.compare) {
    return "Pair only if the numbers are the same. If they differ, something else may be "
           "posing as the device.";
  }
  return "This closes once the device is paired. The number is shown only here, and only for "
         "this pairing.";
}

ui::Element PairingSheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", title(), ui::LabelStyle::Heading));
  rows.push_back(ui::paragraph("introduction", introduction()));
  rows.push_back(ui::label("passkey", passkeyText(prompt_.passkey), ui::LabelStyle::Display));
  rows.push_back(ui::paragraph("footnote", footnote()));
  // No default button, as on the review sheet: a key typed on the keyboard being paired, or meant
  // for another window, must not answer it.
  std::vector<ui::Element> buttons{
      ui::spacer("gap"),
      ui::button("cancel", "Cancel", {lifetime_.token(), [this] { finish(false); }})};
  if (prompt_.compare) {
    buttons.push_back(ui::button("pair", "Pair", {lifetime_.token(), [this] { finish(true); }}));
  }
  rows.push_back(ui::row("answer", std::move(buttons)));
  return ui::column("sheet", std::move(rows));
}

uint32_t PairingSheet::height() const {
  // Each line and row as tall as the text makes it; the passkey's display line is two lines.
  auto growth = look_.growth();
  return 2 * kPadding + kHeading + growth + kDisplay + 2 * growth +
         (kLine + growth) * (look_.lines(introduction()) + look_.lines(footnote())) + kButtons +
         growth + 5 * kGap;
}

base::Async<bool> PairingSheet::run(bool &shown) {
  shown = false;
  if (done_) {
    co_return answer_;
  }
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  if (!look_.opened || !co_await host.window().open("Pair a device", window::Role::kTrusted)) {
    base::logWarning("The pairing sheet for %s could not be shown.", prompt_.device.c_str());
    co_return false;
  }
  co_await host.window().setSize(kWidth, height());
  if (host.start()) {
    shown = true;
    host.invalidate();
  } else {
    finish(false);
  }
  while (!done_) {
    co_await waiters_;
  }

  lifetime_.cancel();
  co_await host.drain();
  host.close();
  co_return answer_;
}

void PairingSheet::end() {
  ended_ = true;
  finish(true);
}

void PairingSheet::finish(bool answer) {
  if (done_) {
    return;
  }
  done_ = true;
  answer_ = answer;
  waiters_.notify();
}
} // namespace desktop::policy
