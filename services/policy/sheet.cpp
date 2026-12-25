/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Review sheets
 *   Desktop Policy Service
 **********************************************************/
#include "sheet.h"

#include "../loader/manifest.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <algorithm>
#include <base/log.h>
#include <keyboard.capnp.h>
#include <network/hosts.h>
#include <utility>

namespace desktop::policy {
namespace {

// The sheet's width and the room its parts take, in logical units, which the key sheet's are too:
// a line of text, a heading or a check box, a row of buttons, as the controls measure them
// (library/ui/buttons.cpp), and the column's gap. Its height follows what it asks.
constexpr uint32_t kWidth = 460;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kLine = 18;
constexpr uint32_t kHeading = 18;
constexpr uint32_t kCheckbox = 18;
constexpr uint32_t kButtons = 22;
constexpr uint32_t kGap = 4;

// What a use a person is asked about allows (loader::bundleUse). The rest are never asked about.
Meaning meaningOfUse(const std::string &entry) {
  static const std::pair<const char *, Meaning> kKnown[] = {
      {"network:internet",
       {"Connect to the internet", "It can send anything it can read, anywhere."}},
      {"network:local",
       {"Connect to devices on your local network",
        "Such as printers and other computers. It can also accept connections from them."}},
      {"wireless",
       {"See and change your Wi-Fi networks",
        "It can join and forget networks and turn Wi-Fi on and off. Nearby networks can reveal "
        "where you are."}},
      {"network:tunnel",
       {"Act as a VPN", "It can route any of this computer's network traffic through itself."}},
      {"devices:hid",
       {"Use game controllers and other input devices",
        "Such as security keys, and keyboard and mouse settings. It cannot see what you type or "
        "where you point."}},
      {"camera", {"Use the camera", "The bar shows a camera while it does."}},
      {"microphone", {"Use the microphone", "The bar shows a microphone while it does."}},
      {"windows:interrupt",
       {"Interrupt you", "For what cannot wait, such as a call, over the lock screen too."}},
      {kLinuxControllers, {"Use game controllers", {}}},
      {loader::kInspectUse.data(),
       {"See your settings and what the computer is doing", "It can ask you to change settings."}},
      {"vms.docker",
       {"Run Docker containers",
        "Containers reach what Linux may reach. You are asked before Linux is given another "
        "folder."}},
      {"vms.guests",
       {"Run virtual machines", "What runs in one reaches only what this application may."}},
  };
  for (const auto &[name, meaning] : kKnown) {
    if (entry == name) {
      return meaning;
    }
  }
  if (entry.starts_with(network::kHostUse)) {
    auto host = entry.substr(network::kHostUse.size());
    if (host.starts_with(network::kAnyUnder)) {
      return {"Connect to any name under " + host.substr(network::kAnyUnder.size()), {}};
    }
    return {"Connect to " + host, {}};
  }
  return {entry, {}};
}
} // namespace

uint32_t Look::lines(const std::string &text) {
  if (text.empty()) {
    return 0;
  }
  // Measured at one scale, though the sheet may be shown at another, where a line's width rounds to
  // a different whole pixel; measuring a few units narrower than the sheet errs toward a line too
  // many.
  constexpr float kText = kWidth - 2 * kPadding - 8;
  auto *faces = fonts.current() ? fonts.current() : fonts.at(120);
  if (!faces) {
    constexpr size_t kPerLine = 60;
    return static_cast<uint32_t>((text.size() + kPerLine - 1) / kPerLine);
  }
  auto lines =
      ui::wrapLines(text, kText, [&](std::string_view part) { return faces->measure(part); });
  return static_cast<uint32_t>(std::max<size_t>(1, lines.size()));
}

Meaning meaningOf(const Item &item) {
  switch (item.kind) {
  case Item::Kind::kFolder:
    return {(item.write ? "Read, change and delete files in " : "Read files in ") + item.name, {}};
  case Item::Kind::kUse:
    break;
  }
  return meaningOfUse(item.name);
}

Sheet::Sheet(base::Executor &executor, Look &look, std::string name, std::string where,
             std::vector<Question> questions, Asking asking)
    : look_(look), name_(std::move(name)), where_(std::move(where)),
      questions_(std::move(questions)), asking_(asking), waiters_(executor),
      host(
          executor, [this] { return view(); }, look.fonts, look.pictures,
          look.appearance.current().colors, hostOptions()) {
  for (size_t index = 0; index < questions_.size(); ++index) {
    checked_.push_back(std::make_unique<ui::State<bool>>(true));
  }
}

ui::WindowHost::Options Sheet::hostOptions() {
  ui::WindowHost::Options options;
  options.name = "review sheet";
  options.padding = kPadding;
  // Only the person may answer, so nothing outside reaches the sheet's controls; the compositor
  // refuses to hand over a trusted window's in any case.
  options.automation = false;
  // Escape declines, as Don't Open does.
  options.intercept = [this](const window::Event &event) {
    if ((event.kind == window::Input::kKey) &&
        (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
        (event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS))) {
      finish(false);
      return true;
    }
    return false;
  };
  // The trusted window has no frame, so the sheet draws its own edge.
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

std::string Sheet::introduction() const {
  switch (asking_) {
  case Asking::kFirst:
    return "This is the first time " + name_ + " is opened. It asks to:";
  case Asking::kMore:
    return name_ + " has changed since you last opened it. It keeps what you allowed before, and "
                   "now also asks to:";
  case Asking::kChanged:
    break;
  }
  // Nothing signs a bundle, so the system cannot say whether this is an update or another program's
  // doing; the person may know.
  auto said =
      name_ +
      " has changed since you last opened it, and the system cannot tell who changed it. Open it "
      "only if you installed the change, or trust the program that did: it gets everything " +
      name_ + " has stored, including documents and secrets.";
  return questions_.empty() ? said : said + " It now also asks to:";
}

std::string Sheet::footnote() const {
  if (questions_.empty()) {
    return "It keeps what you allowed before. You can change that in Settings > Privacy.";
  }
  return "Uncheck anything it should not do. You can change this later in Settings > Privacy.";
}

std::string Sheet::reason(const Question &question) const {
  return question.reason.empty() ? std::string()
                                 : name_ + " says: \u201c" + question.reason + "\u201d";
}

ui::Element Sheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", "Open " + name_ + "?", ui::LabelStyle::Heading));
  rows.push_back(ui::label("where", where_, ui::LabelStyle::Secondary));
  rows.push_back(ui::paragraph("introduction", introduction()));
  for (size_t index = 0; index < questions_.size(); ++index) {
    const auto &question = questions_[index];
    auto meaning = meaningOf(question.item);
    auto key = "item" + std::to_string(index);
    rows.push_back(ui::checkbox(key, meaning.text, checked_[index]->bind()));
    if (!meaning.detail.empty()) {
      rows.push_back(ui::paragraph(key + "-detail", meaning.detail, ui::LabelStyle::Secondary));
    }
    if (auto why = reason(question); !why.empty()) {
      rows.push_back(ui::paragraph(key + "-reason", why, ui::LabelStyle::Secondary));
    }
  }
  rows.push_back(ui::paragraph("footnote", footnote(), ui::LabelStyle::Secondary));
  // No default button: a key meant for another window must not open the application.
  rows.push_back(
      ui::row("answer",
              {ui::spacer("gap"),
               ui::button("decline", "Don't Open", {lifetime_.token(), [this] { finish(false); }}),
               ui::button("open", "Open", {lifetime_.token(), [this] { finish(true); }})}));
  return ui::column("sheet", std::move(rows));
}

uint32_t Sheet::height() const {
  // The title, the path, the introduction, the footnote and the buttons, with the gaps between,
  // each line and row as tall as the text makes it.
  auto growth = look_.growth();
  auto line = kLine + growth;
  auto height = 2 * kPadding + kHeading + growth + line + line * look_.lines(introduction()) +
                line * look_.lines(footnote()) + kButtons + growth + 4 * kGap;
  for (const auto &question : questions_) {
    height += kCheckbox + growth + kGap;
    for (const auto &text : {meaningOf(question.item).detail, reason(question)}) {
      height += text.empty() ? 0 : line * look_.lines(text) + kGap;
    }
  }
  return height;
}

base::Async<std::optional<std::vector<bool>>> Sheet::run(bool &shown) {
  shown = false;
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  if (!look_.opened ||
      !co_await host.window().open(("Open " + name_).c_str(), window::Role::kTrusted)) {
    base::logWarning("The review sheet for %s could not be shown.", where_.c_str());
    co_return std::nullopt;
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
  if (!open_) {
    co_return std::nullopt;
  }
  std::vector<bool> answers;
  for (const auto &checked : checked_) {
    answers.push_back(checked->get());
  }
  co_return answers;
}

void Sheet::finish(bool open) {
  if (done_) {
    return;
  }
  done_ = true;
  open_ = open;
  waiters_.notify();
}
} // namespace desktop::policy
