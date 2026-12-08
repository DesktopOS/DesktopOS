/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Setup's pages share
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "worker.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <vector>

namespace desktop::setup::app {

// The window, to the pages in it. It belongs to the window's thread.
class Frame {
public:
  virtual ~Frame() = default;

  // Runs an operation with `doing` as what the window says it is doing, such as "Formatting Data",
  // and shows what it told and why it failed. `then`, if any, hears how it ended first.
  virtual void perform(std::string doing, Worker::Operation operation,
                       std::function<void(const Outcome &)> then = {}) = 0;

  // Whether an operation is running, when nothing else can be started.
  virtual bool busy() const = 0;

  // Rebuilds the window, and its commands, after a change to what they show.
  virtual void changed() = 0;

  virtual std::weak_ptr<bool> lifetime() const = 0;
  virtual ui::Fonts &fonts() = 0;
};

// A problem the library found, for a question to show. Only the first, which is the cause.
class FirstProblem : public Report {
public:
  void problem(Problem, const std::string &said) override {
    if (text.empty()) {
      text = said;
    }
  }
  void step(const std::string &) override {}
  void progress(Stage, const std::string &, uint64_t, uint64_t) override {}

  std::string text;
};

// The library's texts start in lower case, and have no final period: one with its first letter in
// upper case, and that as a sentence.
std::string capitalized(std::string text);
std::string sentence(std::string text);

// A dialog's parts, from the top down, which is as tall as they are.
class Sheet {
public:
  Sheet(ui::Fonts &fonts, float width) : fonts_(fonts), width_(width) {}

  void say(std::string text, ui::LabelStyle style = ui::LabelStyle::Normal);

  // A grid of ui::labelled rows, each with one control of a line's height.
  void fields(std::vector<ui::Element> rows);

  // The buttons, at the right.
  void answer(std::vector<ui::Element> buttons);

  // The dialog, which takes the keyboard and which Escape dismisses.
  ui::Popup dialog(ui::Id id, std::string title, ui::Action dismissed);

private:
  void add(ui::Element part, float height);

  ui::Fonts &fonts_;
  float width_;
  float height_ = 0;
  std::vector<ui::Element> parts_;
};
} // namespace desktop::setup::app
