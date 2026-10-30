/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Review sheets
 *   Desktop Policy Service
 **********************************************************/
#include "sheet.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <base/log.h>
#include <keyboard.capnp.h>
#include <utility>

namespace desktop::policy {
namespace {

// The sheet's width and the room its parts take, in logical units. Its height follows what it asks.
constexpr uint32_t kWidth = 460;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kLine = 18;
constexpr uint32_t kHeading = 22;
constexpr uint32_t kCheckbox = 22;
constexpr uint32_t kButtons = 28;
constexpr uint32_t kGap = 4;

// About how many lines a paragraph takes at the sheet's width.
uint32_t linesOf(const std::string &text) {
  constexpr size_t kPerLine = 64;
  return text.empty() ? 0 : static_cast<uint32_t>((text.size() + kPerLine - 1) / kPerLine);
}

// What a service's use means, for the services a bundle may declare. Anything else is named.
Meaning meaningOfUse(const std::string &entry) {
  static const std::pair<const char *, Meaning> kKnown[] = {
      {"windows", {"Show windows", {}}},
      {"audio", {"Play and record sound", {}}},
      {"network", {"Use network connections within this computer", {}}},
      {"network:internet", {"Reach the internet, and look names up on it", {}}},
      {"network:local", {"Reach devices on your local network, and be reached from it", {}}},
      {"devices:gpu",
       {"Draw with the graphics processor",
        "The graphics driver cannot yet keep a program from stalling the display until the "
        "computer restarts."}},
      {"open", {"Open applications and files", {}}},
      {"stats", {"Read what the computer is doing: its programs, memory and devices", {}}},
      {"wireless", {"See and join Wi-Fi networks", {}}},
      {"keys", {"Reach the key agent, without using any of your keys", {}}},
      {"keys:ssh", {"Ask to use your SSH keys, each the first time it is used", {}}},
      {"keys:password",
       {"Ask for your passwords to websites and servers, each the first time", {}}},
  };
  for (const auto &[name, meaning] : kKnown) {
    if (entry == name) {
      return meaning;
    }
  }
  if (std::string_view(entry).starts_with("keys:ssh/")) {
    return {"Ask to use your SSH key \u201c" + entry.substr(9) + "\u201d the first time it does",
            {}};
  }
  if (std::string_view(entry).starts_with("keys:password/")) {
    return {"Ask for your passwords to " + entry.substr(14) + " the first time it does", {}};
  }
  auto colon = entry.find(':');
  if (colon == std::string::npos) {
    return {"Use the " + entry + " service", {}};
  }
  return {"Use the " + entry.substr(0, colon) + " service's " + entry.substr(colon + 1), {}};
}
} // namespace

Meaning meaningOf(const Item &item) {
  switch (item.kind) {
  case Item::Kind::kJit:
    return {"Compile code as it runs", {}};
  case Item::Kind::kFolder:
    return {(item.write ? "Read and change what is in " : "Read what is in ") + item.name, {}};
  case Item::Kind::kEverything:
    return {"Everything you can reach: all of your files, the network and the rest",
            "It has no manifest to say what it needs."};
  case Item::Kind::kUse:
    break;
  }
  return meaningOfUse(item.name);
}

Sheet::Sheet(base::Executor &executor, Look &look, std::string name, std::string where,
             std::vector<Question> questions, bool update)
    : look_(look), name_(std::move(name)), where_(std::move(where)),
      questions_(std::move(questions)), update_(update), waiters_(executor),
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
  if ((questions_.size() == 1) && (questions_.front().item.kind == Item::Kind::kEverything)) {
    return name_ + " declares nothing it needs, so it would have everything you have. Open it "
                   "only if you trust it as you would a program you run yourself.";
  }
  if (update_) {
    return name_ + " has changed, and now asks for more. It keeps what you allowed before. "
                   "Uncheck anything below it should not have.";
  }
  return name_ + " is being opened for the first time, and asks for what is below. Uncheck "
                 "anything it should not have.";
}

ui::Element Sheet::view() {
  std::vector<ui::Element> rows;
  rows.push_back(ui::label("title", "Open " + name_ + "?", ui::LabelStyle::Heading));
  rows.push_back(ui::paragraph("introduction", introduction()));
  rows.push_back(ui::label("where", where_, ui::LabelStyle::Secondary));
  for (size_t index = 0; index < questions_.size(); ++index) {
    const auto &question = questions_[index];
    auto meaning = meaningOf(question.item);
    auto key = "item" + std::to_string(index);
    rows.push_back(ui::checkbox(key, meaning.text, checked_[index]->bind()));
    if (!question.reason.empty()) {
      rows.push_back(ui::paragraph(key + "-reason", question.reason, ui::LabelStyle::Secondary));
    }
    if (!meaning.caution.empty()) {
      rows.push_back(ui::paragraph(key + "-caution", meaning.caution, ui::LabelStyle::Secondary));
    }
  }
  // No default button: a key meant for another window must not open the application.
  rows.push_back(
      ui::row("answer",
              {ui::spacer("gap"),
               ui::button("decline", "Don't Open", {lifetime_.token(), [this] { finish(false); }}),
               ui::button("open", "Open", {lifetime_.token(), [this] { finish(true); }})}));
  return ui::column("sheet", std::move(rows));
}

uint32_t Sheet::height() const {
  auto height =
      2 * kPadding + kHeading + kLine * linesOf(introduction()) + kLine + kButtons + 4 * kGap;
  for (const auto &question : questions_) {
    height += kCheckbox + kGap;
    height += kLine * (linesOf(question.reason) + linesOf(meaningOf(question.item).caution));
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
