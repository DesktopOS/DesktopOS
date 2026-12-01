/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal find bar
 *   Desktop Core Program
 **********************************************************/
#include "findbar.h"

#include <algorithm>
#include <cmath>
#include <keyboard.capnp.h>
#include <ui/controls.h>
#include <utility>

namespace desktop::terminal {
namespace {
// Keeps the field's key path in one place: the row's key, then the field's.
constexpr const char *kField = "field";
constexpr const char *kFieldPath = "bar/field";
} // namespace

FindBar::FindBar(Events events) : events_(std::move(events)) {}

bool FindBar::restyle(const ui::Appearance &appearance, uint32_t scale) {
  colors_ = appearance.colors;
  auto faces = ui::Faces::open(appearance.ui.family, appearance.ui.size, scale, false);
  if (!faces) {
    return false;
  }
  faces_ = std::move(faces);
  tree_.measure([this](std::string_view value) { return faces_->measure(value); });
  tree_.textGrowth(faces_->growth());
  if (shown_) {
    declare();
  }
  return true;
}

ui::Element FindBar::view() {
  auto field = ui::field(kField, "Find", text_.bind(), {.compact = true});
  field.width = ui::fill();
  field.height = ui::textHeight(22);
  field.action = {lifetime_.token(), events_.older};

  // As wide as "9999 of 9999", and at least 72, so the buttons after it hold still as it changes; a
  // count too wide for its space is clipped.
  auto count = ui::label("count", status_);
  count.width =
      ui::fixed(std::max(72.0f, faces_ ? std::ceil(faces_->measure("9999 of 9999")) : 0.0f));
  count.height = ui::textHeight(22);

  auto button = [this](const char *key, const char *name, float width,
                       const std::function<void()> &run) {
    auto made = ui::button(key, name, ui::Action{lifetime_.token(), run});
    made.width = ui::fixed(width);
    made.height = ui::textHeight(22);
    return made;
  };
  return ui::row("bar",
                 {std::move(field), std::move(count), button("older", "Older", 56, events_.older),
                  button("newer", "Newer", 56, events_.newer),
                  button("close", "×", 22, events_.closed)});
}

void FindBar::declare() {
  if (!faces_) {
    return;
  }
  tree_.update(view());
  tree_.layout(width_, height(), 4);
}

void FindBar::open() {
  shown_ = true;
  focused_ = true;
  declare();
  tree_.focusWindow(true);
  tree_.act(kFieldPath, ui::Act::Focus);
  tree_.selectAll();
}

void FindBar::close() {
  shown_ = false;
  focused_ = false;
}

void FindBar::focus() {
  if (shown_) {
    focused_ = true;
    tree_.focusWindow(true);
    tree_.act(kFieldPath, ui::Act::Focus);
  }
}

void FindBar::blur() {
  focused_ = false;
  tree_.focusWindow(false);
}

void FindBar::setStatus(std::string status) {
  if (status != status_) {
    status_ = std::move(status);
    declare();
  }
}

void FindBar::noticeEdits() {
  if (text_.get() != reported_) {
    reported_ = text_.get();
    if (events_.changed) {
      events_.changed();
    }
  }
}

bool FindBar::accept(const window::Event &event, bool shift) {
  if (!faces_) {
    return false;
  }
  if (event.kind == window::Input::kKey &&
      event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE)) {
    auto key = static_cast<::Key>(event.key);
    if (key == ::Key::ESCAPE) {
      if (events_.closed) {
        events_.closed();
      }
      return true;
    }
    if (shift && (key == ::Key::ENTER || key == ::Key::KP_ENTER)) {
      if (events_.newer) {
        events_.newer();
      }
      return true;
    }
  }
  auto changed = input_.accept(tree_, event);
  noticeEdits();
  declare();
  return changed;
}

base::Async<bool> FindBar::clipboard(window::Window &window) {
  auto changed = co_await input_.clipboard(tree_, window);
  noticeEdits();
  declare();
  co_return changed;
}

bool FindBar::hasSelection() {
  auto target = tree_.textTarget();
  return target && !target->selected.empty();
}

void FindBar::paint(SkCanvas &canvas, float width) {
  if (!faces_) {
    return;
  }
  width_ = width;
  declare();
  canvas.clear(drawing::opaque(colors_.face));
  (void)ui::paint(canvas, tree_, *faces_, pictures_, colors_);
}
} // namespace desktop::terminal
