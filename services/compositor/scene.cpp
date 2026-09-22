/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#include "scene.h"
#include "include/core/SkImage.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkPixmap.h"
#include <cmath>
#include <drawing/raster.h>
#include <ui/theme.h>

namespace desktop::compositor {
namespace {

// The arrow as the outline it is rather than as a bitmap somebody has to decode to read, so that a
// denser screen draws a larger arrow and not a blockier one. Twelve logical units by nineteen, with
// the tip of it at the cell's own origin: that is the point the pointer is at, so it is the point
// everything else here is measured from.
constexpr float kCursorWidth = 12;
constexpr float kCursorHeight = 19;

// It is drawn twice, because an arrow in one colour on a screen that might be that colour is an
// arrow nobody can find. The fill is white and the outline black, and the outline is a stroke drawn
// under a clip of this same path -- so the black lies inside the boundary below rather than around
// it, and the arrow covers exactly the cell and no more.
constexpr float kCursorOutlineWidth = 2;
constexpr uint32_t kCursorOutline = 0x00000000;
constexpr uint32_t kCursorFill = 0x00ffffff;

SkPath cursorArrow() {
  return SkPathBuilder()
      .moveTo(0, 0)
      .lineTo(0, 16.6f)
      .lineTo(3.9f, 12.7f)
      .lineTo(6.3f, 18.6f)
      .lineTo(8.6f, 17.6f)
      .lineTo(6.2f, 11.8f)
      .lineTo(10.6f, 11.8f)
      .close()
      .detach();
}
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

void Scene::raise(uint32_t window) {
  for (auto entry = windows_.begin(); entry != windows_.end(); ++entry) {
    if (entry->identifier != window) {
      continue;
    }

    if (entry + 1 == windows_.end()) {
      return;
    }

    // Rotated rather than erased and pushed, so the windows it passes keep their order relative to
    // each other. What it covers has to be drawn again, because it was not drawn over before.
    auto moved = std::move(*entry);
    windows_.erase(entry);
    damage(moved.frame);
    windows_.push_back(std::move(moved));
    return;
  }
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

  // Nothing is damaged for a window that was already being drawn. A commit says which of its pixels
  // changed and that is what the caller passes to damageWindow; a window that swapped to the other
  // of two buffers it had already drawn the same thing into has changed nothing.
  //
  // A first buffer is different. Until one arrives the window is skipped whole, chrome included, so
  // the damage that placed it is spent painting the background over it -- and the commit that
  // follows damages only the content. The frame has to be marked at the moment there is something
  // to draw it around, or a window keeps the borders it never got.
  auto drawn = existing->shown();
  auto outdated = existing->outdated();
  existing->buffer = buffer;
  existing->fittedWidth = existing->where.width;
  existing->fittedHeight = existing->where.height;

  // What an outdated buffer left uncovered or cropped is now the client's to draw, and a commit's
  // damage only says what changed since its last frame.
  if (drawn && outdated) {
    damage(existing->where);
  }

  if (existing->shown() != drawn) {
    damage(existing->frame);
  }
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

  // A buffer copied pixel for pixel moves rectangle for rectangle. One that is resampled has the
  // pixels a rectangle of it reaches found the same way draw() finds them -- by mapping the edges
  // and rounding outward, so that a rectangle rounded here never leaves a pixel of the screen
  // stale.
  if (buffer.pixels == nullptr || !existing->resampled()) {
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

void Scene::fill(SkCanvas &canvas, const Rectangle &what, uint32_t color) {
  SkPaint paint;
  paint.setColor(drawing::opaque(color));
  canvas.drawRect(drawing::rectangle(what), paint);
}

void Scene::draw(SkCanvas &canvas, const Window &window, const Rectangle &what) {
  // The chrome first, because it is what fills the part of a window the client's buffer does not
  // reach. Nothing of it is drawn twice: the content is painted from the buffer below.
  if (window.decorated()) {
    frame_.paint(canvas, window.frame, window.chrome, what);
  }

  const auto &buffer = window.buffer;
  const auto &where = window.where;

  // What is left after the chrome. A damage rectangle covers the frame, so the buffer is copied
  // into the part of it the content reaches and nowhere else.
  auto part = where.meet(what);
  if (part.empty()) {
    return;
  }

  // An outdated buffer is copied unscaled into the corner it was drawn from, and what it does not
  // reach is the face colour rather than whatever was under it.
  auto target = where;
  if (!window.resampled()) {
    target.width = buffer.width;
    target.height = buffer.height;
    if (!target.holds(part)) {
      fill(canvas, part, ui::theme::face);
    }
    part = part.meet(target);
    if (part.empty()) {
      return;
    }
  }

  const SkPixmap pixels(
      SkImageInfo::Make(buffer.width, buffer.height, kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
      buffer.pixels, buffer.stride);
  // The raster canvas consumes this borrowed image synchronously. The compositor
  // retains the submitted buffer until composition/display completion.
  auto image = SkImages::RasterFromPixmap(pixels, nullptr, nullptr);
  if (!image) {
    return;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(part));
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  canvas.drawImageRect(image, drawing::rectangle(target), SkSamplingOptions(SkFilterMode::kNearest),
                       &paint);
}

float Scene::cursorFactor() const {
  auto factor = static_cast<float>(output_.scale) / kUnitScale;
  return factor > 0 ? factor : 1;
}

Rectangle Scene::cursor() const {
  if (!cursorShown_) {
    return {};
  }

  // Rounded outward, so that the rectangle the arrow damages is never smaller than the arrow: a
  // pixel left out here is a pixel of an old arrow left on the screen.
  auto factor = cursorFactor();
  auto left = cursorX_ < 0 ? 0 : static_cast<uint32_t>(cursorX_);
  auto top = cursorY_ < 0 ? 0 : static_cast<uint32_t>(cursorY_);

  return Rectangle{left, top, static_cast<uint32_t>(std::ceil(kCursorWidth * factor)),
                   static_cast<uint32_t>(std::ceil(kCursorHeight * factor))}
      .meet({0, 0, output_.width, output_.height});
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

void Scene::drawCursor(SkCanvas &canvas, const Rectangle &what) {
  auto arrow = cursorArrow();

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  canvas.translate(static_cast<float>(cursorX_), static_cast<float>(cursorY_));
  canvas.scale(cursorFactor(), cursorFactor());

  // Everything below is in the cell's own units. Clipping to the arrow first is what keeps the
  // outline inside it: a stroke sits astride the boundary it follows, and the half of it that would
  // have fallen outside is the half the clip takes away.
  canvas.clipPath(arrow, SkClipOp::kIntersect, true);

  SkPaint paint;
  paint.setAntiAlias(true);
  paint.setColor(drawing::opaque(kCursorFill));
  canvas.drawRect(SkRect::MakeWH(kCursorWidth, kCursorHeight), paint);

  paint.setColor(drawing::opaque(kCursorOutline));
  paint.setStyle(SkPaint::kStroke_Style);
  paint.setStrokeWidth(kCursorOutlineWidth);
  canvas.drawPath(arrow, paint);
}

std::vector<Rectangle> Scene::composite() {
  std::vector<Rectangle> shown;
  auto surface =
      drawing::wrapRaster({output_.pixels, output_.width, output_.height, output_.stride});
  if (!surface) {
    return shown;
  }
  auto &canvas = *surface->getCanvas();

  for (const auto &what : damage_) {
    // The lowest window that covers the whole of this rectangle hides everything under it, so
    // drawing starts there and the background is not painted.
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
      fill(canvas, what, background_);
    }

    for (auto index = from; index < windows_.size(); ++index) {
      const auto &window = windows_[index];
      if (!window.shown()) {
        continue;
      }

      auto part = window.frame.meet(what);
      if (!part.empty()) {
        draw(canvas, window, part);
      }
    }

    // Last, and over everything. A window that was redrawn under the arrow is a window that drew
    // over it, so the arrow is put back inside every rectangle it falls in rather than only when it
    // moved.
    if (cursorShown_) {
      auto part = cursor().meet(what);
      if (!part.empty()) {
        drawCursor(canvas, part);
      }
    }

    shown.push_back(what);
  }

  damage_.clear();
  return shown;
}
} // namespace desktop::compositor
