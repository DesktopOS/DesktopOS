/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#include "scene.h"
#include <cstring>

namespace desktop::compositor {
namespace {

// The arrow, kept as the picture it is rather than as two bitmaps somebody has to decode to read.
// A space is what shows through, `o` is the outline and `X` is the fill -- an arrow drawn in one
// colour on a screen that might be that colour is an arrow nobody can find.
constexpr const char *kCursorArt[] = {
    "o           ", //
    "oo          ", //
    "oXo         ", //
    "oXXo        ", //
    "oXXXo       ", //
    "oXXXXo      ", //
    "oXXXXXo     ", //
    "oXXXXXXo    ", //
    "oXXXXXXXo   ", //
    "oXXXXXXXXo  ", //
    "oXXXXXXXXXo ", //
    "oXXXXXXoooo ", //
    "oXXXoXXo    ", //
    "oXo oXXo    ", //
    "oo   oXXo   ", //
    "o    oXXo   ", //
    "      oXXo  ", //
    "      oXXo  ", //
    "       oo   ", //
};

constexpr uint32_t kCursorWidth = 12;
constexpr uint32_t kCursorHeight = sizeof(kCursorArt) / sizeof(kCursorArt[0]);
constexpr uint32_t kCursorOutline = 0x00000000;
constexpr uint32_t kCursorFill = 0x00ffffff;
} // namespace

void Scene::attach(const Output &output, desktop::font::Face *title) {
  output_ = output;
  title_ = title;
  frame_ = Frame(output_.scale, title_);
  damage_.clear();
  damage(Rectangle{0, 0, output_.width, output_.height});
}

Scene::Window *Scene::find(uint32_t window) {
  for (auto &existing : windows_) {
    if (existing.identifier == window) {
      return &existing;
    }
  }

  return nullptr;
}

void Scene::place(uint32_t window, const Rectangle &frame, const Rectangle &content) {
  auto *existing = find(window);
  if (existing == nullptr) {
    windows_.push_back(Window{window, frame, content, {}, {}});
    damage(frame);
    return;
  }

  if (existing->frame == frame && existing->where == content) {
    return;
  }

  // Both, because the pixels it has left are as much of a change as the ones it has taken.
  damage(existing->frame);
  existing->frame = frame;
  existing->where = content;
  damage(frame);
}

void Scene::decorate(uint32_t window, const Chrome &chrome) {
  auto *existing = find(window);
  if (existing == nullptr || existing->chrome == chrome) {
    return;
  }

  existing->chrome = chrome;
  if (!existing->decorated()) {
    return;
  }

  // Only the caption. The border is the same border whether a window is being typed at or a button
  // under the pointer, so redrawing it would be redrawing what nothing changed.
  damage(frame_.captionOf(existing->frame));
}

void Scene::forget(uint32_t window) {
  for (auto entry = windows_.begin(); entry != windows_.end(); ++entry) {
    if (entry->identifier != window) {
      continue;
    }

    damage(entry->frame);
    windows_.erase(entry);
    return;
  }
}

void Scene::show(uint32_t window, const Buffer &buffer) {
  auto *existing = find(window);
  if (existing == nullptr) {
    return;
  }

  // Nothing is damaged here. A commit says which of its pixels changed and that is what the caller
  // passes to damageWindow; a window that swapped to the other of two buffers it had already drawn
  // the same thing into has changed nothing.
  existing->buffer = buffer;
}

void Scene::damage(const Rectangle &what) {
  auto within = what.meet(Rectangle{0, 0, output_.width, output_.height});
  if (within.empty()) {
    return;
  }

  for (auto &existing : damage_) {
    if (existing.holds(within)) {
      return;
    }
  }

  if (damage_.size() >= kMaximumDamage) {
    auto all = within;
    for (const auto &existing : damage_) {
      all = all.join(existing);
    }

    damage_.clear();
    damage_.push_back(all);
    return;
  }

  damage_.push_back(within);
}

void Scene::damageWindow(uint32_t window, const Rectangle &what) {
  const auto *existing = find(window);
  if (existing == nullptr || existing->where.empty()) {
    return;
  }

  const auto &where = existing->where;
  const auto &buffer = existing->buffer;

  // A buffer the size of the place it is drawn in moves rectangle for rectangle. One that is not
  // is being scaled, and the pixels a rectangle of it reaches are found the same way draw() finds
  // them -- by mapping the edges and rounding outward, so that a rectangle rounded here never
  // leaves a pixel of the screen stale.
  if (buffer.pixels == nullptr || (buffer.width == where.width && buffer.height == where.height)) {
    damage(Rectangle{where.x + what.x, where.y + what.y, what.width, what.height});
    return;
  }

  if (buffer.width == 0 || buffer.height == 0) {
    return;
  }

  auto scaleUp = [](uint32_t value, uint32_t from, uint32_t to, bool up) {
    auto scaled = (static_cast<uint64_t>(value) * to + (up ? from - 1 : 0)) / from;
    return static_cast<uint32_t>(scaled > to ? to : scaled);
  };

  auto left = scaleUp(what.x, buffer.width, where.width, false);
  auto top = scaleUp(what.y, buffer.height, where.height, false);
  auto right = scaleUp(what.x + what.width, buffer.width, where.width, true);
  auto foot = scaleUp(what.y + what.height, buffer.height, where.height, true);

  if (left >= right || top >= foot) {
    return;
  }

  damage(Rectangle{where.x + left, where.y + top, right - left, foot - top});
}

void Scene::fill(const Rectangle &what, uint32_t color) {
  for (uint32_t line = 0; line < what.height; ++line) {
    auto *pixels = rowAt(what.y + line) + what.x;
    for (uint32_t offset = 0; offset < what.width; ++offset) {
      pixels[offset] = color;
    }
  }
}

void Scene::draw(const Window &window, const Rectangle &what) {
  // The chrome first, because it is what fills the part of a window the client's buffer does not
  // reach. Nothing of it is drawn twice: the content is painted from the buffer below.
  if (window.decorated()) {
    frame_.paint(output_, window.frame, window.chrome, what);
  }

  const auto &buffer = window.buffer;
  const auto &where = window.where;

  // What is left after the chrome. A damage rectangle covers the frame, so the buffer is copied
  // into the part of it the content reaches and nowhere else.
  auto part = where.meet(what);
  if (part.empty()) {
    return;
  }

  // The ordinary case, and the only one a client that drew at the scale it was told takes: the
  // buffer is the size of the place it goes, so a row of it is a row of the screen.
  if (buffer.width == where.width && buffer.height == where.height) {
    for (uint32_t line = 0; line < part.height; ++line) {
      const auto *from = rowOf(buffer, part.y + line - where.y) + (part.x - where.x);
      auto *to = rowAt(part.y + line) + part.x;
      std::memcpy(to, from, static_cast<size_t>(part.width) * sizeof(uint32_t));
    }

    return;
  }

  // And the case where it is not: a client that could not draw at the scale it was asked for, or
  // one whose frame answers a configuration the window has already left. Nearest neighbour, which
  // is what a compositor with no filter of its own can honestly do; it is the wrong picture only
  // for as long as it takes the client to send the right one.
  if (buffer.width == 0 || buffer.height == 0 || where.width == 0 || where.height == 0) {
    return;
  }

  for (uint32_t line = 0; line < part.height; ++line) {
    auto source = static_cast<uint32_t>(static_cast<uint64_t>(part.y + line - where.y) *
                                        buffer.height / where.height);
    const auto *from = rowOf(buffer, source);
    auto *to = rowAt(part.y + line) + part.x;

    for (uint32_t offset = 0; offset < part.width; ++offset) {
      auto column = static_cast<uint32_t>(static_cast<uint64_t>(part.x + offset - where.x) *
                                          buffer.width / where.width);
      to[offset] = from[column];
    }
  }
}

uint32_t Scene::cursorFactor() const {
  auto factor = (output_.scale + kUnitScale / 2) / kUnitScale;
  return factor ? factor : 1;
}

Rectangle Scene::cursor() const {
  if (!cursorShown_) {
    return {};
  }

  auto factor = cursorFactor();
  auto left = cursorX_ < 0 ? 0 : static_cast<uint32_t>(cursorX_);
  auto top = cursorY_ < 0 ? 0 : static_cast<uint32_t>(cursorY_);

  return Rectangle{left, top, kCursorWidth * factor, kCursorHeight * factor}.meet(
      {0, 0, output_.width, output_.height});
}

void Scene::placeCursor(int32_t x, int32_t y) {
  if (cursorShown_ && cursorX_ == x && cursorY_ == y) {
    return;
  }

  // Both, because the pixels it has left are as much of a change as the ones it has taken.
  damage(cursor());
  cursorX_ = x;
  cursorY_ = y;
  cursorShown_ = true;
  damage(cursor());
}

void Scene::hideCursor() {
  if (!cursorShown_) {
    return;
  }

  damage(cursor());
  cursorShown_ = false;
}

void Scene::drawCursor(const Rectangle &what) {
  auto factor = cursorFactor();

  for (auto y = what.y; y < what.bottom(); ++y) {
    auto row = (y - static_cast<uint32_t>(cursorY_)) / factor;
    if (row >= kCursorHeight) {
      continue;
    }

    auto *pixels = rowAt(y);
    const auto *art = kCursorArt[row];

    for (auto x = what.x; x < what.right(); ++x) {
      auto column = (x - static_cast<uint32_t>(cursorX_)) / factor;
      if (column >= kCursorWidth) {
        continue;
      }

      if (art[column] == 'o') {
        pixels[x] = kCursorOutline;
      } else if (art[column] == 'X') {
        pixels[x] = kCursorFill;
      }
    }
  }
}

std::vector<Rectangle> Scene::composite() {
  std::vector<Rectangle> shown;
  if (output_.pixels == nullptr) {
    damage_.clear();
    return shown;
  }

  for (const auto &what : damage_) {
    // The lowest window that covers the whole of this rectangle hides everything under it, so
    // drawing starts there and the background is not painted at all. A screen with one window
    // filling it is the common case and this is what makes it one copy per row rather than a clear
    // and a copy.
    size_t from = 0;
    bool background = true;

    for (size_t index = windows_.size(); index > 0; --index) {
      const auto &window = windows_[index - 1];
      if (window.shown() && window.frame.holds(what)) {
        from = index - 1;
        background = false;
        break;
      }
    }

    if (background) {
      fill(what, background_);
    }

    for (auto index = from; index < windows_.size(); ++index) {
      const auto &window = windows_[index];
      if (!window.shown()) {
        continue;
      }

      auto part = window.frame.meet(what);
      if (!part.empty()) {
        draw(window, part);
      }
    }

    // Last, and over everything. A window that was redrawn under the arrow is a window that drew
    // over it, so the arrow is put back inside every rectangle it falls in rather than only when it
    // moved.
    if (cursorShown_) {
      auto part = cursor().meet(what);
      if (!part.empty()) {
        drawCursor(part);
      }
    }

    shown.push_back(what);
  }

  damage_.clear();
  return shown;
}
} // namespace desktop::compositor
