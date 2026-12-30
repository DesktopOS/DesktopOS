/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal find bar
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <base/async.h>
#include <drawing/skia.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <ui/input.h>
#include <ui/paint.h>
#include <window/window.h>

namespace desktop::terminal {

// The field a person types what to find in, with the count of what was found and the buttons that
// move between it. It is a small tree of the framework's controls, drawn into an overlay of the
// Screen's rather than a window, so it keeps what a text field does: typing, the caret and
// selection, the clipboard. It knows nothing of the screen it searches; the Session joins them. See
// services/terminal.md#finding-text.
class FindBar {
public:
  // In logical units: the bar's height before the text grows, 22-unit controls with 4 above and
  // below, and the width it takes if the window has it.
  static constexpr float kHeight = 30;
  static constexpr float kWidth = 430;

  struct Events {
    std::function<void()> changed; // The text changed.
    std::function<void()> older;   // Enter, or Older: toward earlier output.
    std::function<void()> newer;   // Shift+Enter, or Newer.
    std::function<void()> closed;  // Escape, or the close button.
  };

  explicit FindBar(Events events);

  // Opens fonts for a window's scale and appearance. False if no font could be opened, and it then
  // cannot be shown.
  bool restyle(const ui::Appearance &appearance, uint32_t scale);

  // Its height: kHeight, with its controls grown with the text of the fonts it last opened.
  float height() const { return kHeight + (faces_ ? faces_->growth() : 0); }

  // Shows the bar with its text selected and the keyboard at it, or moves the keyboard back to it.
  void open();
  void close();
  bool shown() const { return shown_; }

  // Whether keys go to the bar rather than the program, which a press in the text gives up.
  void focus();
  void blur();
  bool focused() const { return shown_ && focused_; }

  const std::string &text() const { return text_.get(); }

  // What it says of the search, such as "3 of 12".
  void setStatus(std::string status);

  // A window event, with its position in the bar's own units. `shift` is whether Shift is held,
  // which turns Enter's direction around. Whether anything drawn changed.
  bool accept(const window::Event &event, bool shift);

  // Whether a Super+C, X, or V reached the field and is waiting; clipboard() carries it out and
  // says whether it changed the text. The window must outlive the call.
  bool clipboardPending() const { return input_.clipboardPending(); }
  base::Async<bool> clipboard(window::Window &window);

  // Its field's caret in the bar's units, while it has the keyboard.
  std::optional<ui::Rect> caret() const { return focused() ? tree_.caret() : std::nullopt; }

  // Whether the text field has a selection of its own, which Super+C takes rather than the
  // screen's.
  bool hasSelection();

  // Lays the bar out for `width` logical units and draws it, filling `canvas`.
  void paint(SkCanvas &canvas, float width);

private:
  ui::Element view();
  void declare();
  void noticeEdits();

  Events events_;
  ui::State<std::string> text_{std::string()};
  std::string reported_;
  std::string status_;
  ui::Lifetime lifetime_;
  ui::Tree tree_;
  ui::Input input_;
  std::unique_ptr<ui::Faces> faces_;
  ui::Pictures pictures_;
  ui::Colors colors_;
  float width_ = kWidth;
  bool shown_ = false;
  bool focused_ = false;
};
} // namespace desktop::terminal
