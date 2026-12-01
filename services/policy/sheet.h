/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Review sheets
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include "approvals.h"
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/paint.h>
#include <vector>

// The review sheet: what an application's manifest asks for, each with a check box, shown in the
// compositor's trusted window, the one surface no other program can draw over or answer. See
// services/policy.md#the-review-sheet.
namespace desktop::policy {

// What every sheet draws with, opened at the first.
struct Look {
  ui::AppearanceSettings appearance;
  ui::Fonts fonts;
  ui::Pictures pictures = ui::Pictures::installed();
  bool opened = false;

  // How many lines a paragraph of `text` takes at a sheet's width, broken between words as the
  // paragraph breaks it, for sizing the sheet before it is shown.
  uint32_t lines(const std::string &text);

  // How much taller each line of text and row of controls is than its height at the default font
  // (Fonts::growth), which a sheet's height adds for each.
  uint32_t growth() { return static_cast<uint32_t>(fonts.growth()); }
};

// One question a sheet asks: an item, and why the application says it needs it, or nothing where
// its manifest gives no reason.
struct Question {
  Item item;
  std::string reason;
};

// What an item lets an application do, in a person's words: a line, which a sheet lists after "It
// asks to:", and where there is more to know, such as what the system cannot yet hold an
// application to, a sentence or two of detail.
struct Meaning {
  std::string text;
  std::string detail;
};
Meaning meaningOf(const Item &item);

// Why a sheet is shown, which its first words say.
enum class Asking : uint8_t {
  // The application was never opened, and its manifest asks for something.
  kFirst,
  // It was, and its manifest now asks for more than was answered.
  kMore,
  // It was, and its bundle changed since (services/policy.md#changed-applications). The questions
  // are what it asks for that was not answered, and may be none.
  kChanged,
};

class Sheet {
public:
  // `name` is the application's bundle name and `where` its program's path, which the sheet shows
  // rather than anything its manifest says about itself.
  Sheet(base::Executor &executor, Look &look, std::string name, std::string where,
        std::vector<Question> questions, Asking asking);
  Sheet(const Sheet &) = delete;
  Sheet &operator=(const Sheet &) = delete;

  // Shows the sheet and waits for the person: one answer per question, true for each left checked,
  // or nothing for Don't Open, Escape, the window closing or the sheet not showing at all, which
  // `shown` then says. Once only.
  base::Async<std::optional<std::vector<bool>>> run(bool &shown);

private:
  ui::Element view();
  ui::WindowHost::Options hostOptions();
  void finish(bool open);

  // What the sheet says above its questions and below them.
  std::string introduction() const;
  std::string footnote() const;

  // Why the application says it needs what `question` asks, attributed to it, or nothing.
  std::string reason(const Question &question) const;

  // The sheet's content size in logical units, from what it asks.
  uint32_t height() const;

  Look &look_;
  std::string name_;
  std::string where_;
  std::vector<Question> questions_;
  Asking asking_;
  std::vector<std::unique_ptr<ui::State<bool>>> checked_;
  ui::Lifetime lifetime_;
  base::Waiters waiters_;
  bool done_ = false;
  bool open_ = false;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::policy
