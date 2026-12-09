/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Setup's pages share
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "../../library/setup/format.h"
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

// What a disk is called: its model, or what kind of device it is.
std::string titleOf(const Disk &disk);

// What a partition is called: its volume's label, or its name in the table.
std::string titleOf(const Partition &partition);

// Overwrites a password once it has been used.
void wipe(std::string &secret);

// A field for a user volume's label, asked for as the user name it makes.
ui::Element userNameField(ui::State<std::string> &name);

// The library's texts start in lower case or with a disk's or partition's name, and have no final
// period: one with its first letter in upper case, and one as a sentence, which says what it is
// that a name at its start names.
std::string capitalized(std::string text);
std::string sentence(std::string text);

// The fields describing a volume to make. A user volume's label is asked for as the user name,
// which it makes (services/storage.md#the-user-name).
class VolumeForm {
public:
  ui::State<std::string> label{std::string()};

  void clear();

  // Its rows of a grid. `asks` asks whether a desktopfs one is a user volume; otherwise one is.
  std::vector<ui::Element> rows(Kind kind, bool asks);

  // The volume they describe, if it can be one, or why not, as a sentence.
  bool read(Kind kind, bool asks, NewVolume &into, std::string &wrong) const;

private:
  // Whether what they describe is a user volume.
  bool user(Kind kind, bool asks) const {
    return (kind == Kind::kDesktop) && (!asks || user_.get());
  }

  ui::State<bool> user_{false};
  ui::State<bool> encrypt_{false};
  ui::State<std::string> password_{std::string()};
  ui::State<std::string> again_{std::string()};
};

// A dialog's parts, from the top down, which is as tall as they are.
class Sheet {
public:
  Sheet(ui::Fonts &fonts, float width) : fonts_(fonts), width_(width) {}

  void say(std::string text, ui::LabelStyle style = ui::LabelStyle::Normal);

  // A checkbox on a line of its own.
  void option(ui::Element checkbox);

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
