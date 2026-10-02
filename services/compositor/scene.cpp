/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#include "scene.h"
#include "include/core/SkImage.h"
#include "include/core/SkRegion.h"
#include <algorithm>
#include <cmath>

namespace desktop::compositor {

void Scene::attach(const Output &output, desktop::font::Face *title, const drawing::Icons *window,
                   const ui::Colors &colors) {
  output_ = output;
  title_ = title;
  frame_ = Frame(output_.scale, title_, window, colors);
  background_ = colors.desktop;
  face_ = colors.face;
  selection_ = colors.selection;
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

  // Both, since the pixels it vacated changed as much as those it now covers.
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

    // Rotated rather than erased and reinserted, so the windows it passes keep their relative
    // order. What it now covers must be redrawn.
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

  // Only the caption. The border does not change with focus or hover, so it is not redrawn.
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

  // Nothing is damaged for a window already being drawn. A commit reports which pixels changed and
  // the caller passes that to damageWindow; a window swapping to another buffer with identical
  // content changed nothing.
  //
  // A first buffer is different. Until one arrives the window is skipped entirely, chrome included,
  // so the damage that placed it was spent painting background, and the following commit damages
  // only the content. The frame must be marked when there is first something to draw it around, or
  // the window never gets its borders.
  auto drawn = existing->shown();
  auto outdated = existing->outdated();
  existing->buffer = buffer;
  existing->fittedWidth = existing->where.width;
  existing->fittedHeight = existing->where.height;

  // Whatever an outdated buffer left uncovered or cropped must now be drawn by the client, and a
  // commit's damage only reports changes since its previous frame.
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

  // Those it holds are dropped, so no pixel is drawn and flushed twice: a window's old frame
  // arriving after the rectangles now inside it would otherwise add to them.
  std::erase_if(damage_, [&within](const Rectangle &existing) { return within.holds(existing); });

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

void Scene::setSmoothResampling(bool smooth) {
  if (smooth == smoothResampling_) {
    return;
  }
  smoothResampling_ = smooth;
  for (const auto &window : windows_) {
    if (window.shown() && window.resampled()) {
      damage(window.where);
    }
  }
}

void Scene::damageWindow(uint32_t window, const Rectangle &what) {
  const auto *existing = find(window);
  if (existing == nullptr || existing->where.empty()) {
    return;
  }

  const auto &where = existing->where;
  const auto &buffer = existing->buffer;

  // An unscaled buffer maps rectangles directly. For a resampled one, the affected screen pixels
  // are found as draw() finds them, by mapping the edges and rounding outward, so no screen pixel
  // is left stale.
  if (buffer.image == nullptr || !existing->resampled()) {
    damage(Rectangle{where.x + what.x, where.y + what.y, what.width, what.height});
    return;
  }

  if (buffer.width() == 0 || buffer.height() == 0) {
    return;
  }

  // Linear filtering blends each screen pixel from the two nearest buffer pixels in each
  // direction, so a changed buffer pixel also changes the screen pixels sampled up to one buffer
  // pixel beyond it.
  auto changed = what;
  if (smoothResampling_) {
    auto left = changed.x ? changed.x - 1 : 0;
    auto top = changed.y ? changed.y - 1 : 0;
    auto right = std::min(changed.x + changed.width + 1, buffer.width());
    auto foot = std::min(changed.y + changed.height + 1, buffer.height());
    changed = {left, top, right > left ? right - left : 0, foot > top ? foot - top : 0};
  }

  auto scaleUp = [](uint32_t value, uint32_t from, uint32_t to, bool up) {
    auto scaled = (static_cast<uint64_t>(value) * to + (up ? from - 1 : 0)) / from;
    return static_cast<uint32_t>(scaled > to ? to : scaled);
  };

  auto left = scaleUp(changed.x, buffer.width(), where.width, false);
  auto top = scaleUp(changed.y, buffer.height(), where.height, false);
  auto right = scaleUp(changed.x + changed.width, buffer.width(), where.width, true);
  auto foot = scaleUp(changed.y + changed.height, buffer.height(), where.height, true);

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
  // Chrome first, since it fills the part of the window the client's buffer does not. Nothing is
  // drawn twice: the content comes from the buffer below.
  if (window.decorated()) {
    frame_.paint(canvas, window.frame, window.chrome, what);
  }

  const auto &buffer = window.buffer;
  const auto &where = window.where;

  // The area inside the chrome. A damage rectangle covers the frame, so the buffer is copied only
  // into the part the content occupies.
  auto part = where.meet(what);
  if (part.empty()) {
    return;
  }

  // An outdated buffer is copied unscaled into its top-left corner, and the uncovered area is
  // filled with the face color.
  auto target = where;
  if (!window.resampled()) {
    target.width = buffer.width();
    target.height = buffer.height();
    if (!target.holds(part)) {
      fill(canvas, part, face_);
    }
    part = part.meet(target);
    if (part.empty()) {
      return;
    }
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(part));
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  canvas.drawImageRect(buffer.image, drawing::rectangle(target),
                       SkSamplingOptions(smoothResampling_ && window.resampled()
                                             ? SkFilterMode::kLinear
                                             : SkFilterMode::kNearest),
                       &paint);
}

float Scene::cursorFactor() const {
  auto factor = static_cast<float>(output_.scale) / kUnitScale;
  return factor > 0 ? factor : 1;
}

Rectangle Scene::cursor() const {
  if (!cursorShown_ || !arrow_) {
    return {};
  }

  // Rounded outward so the damaged rectangle is never smaller than the arrow; a missed pixel would
  // leave part of an old arrow on screen. The hotspot is the pointer position, so the image extends
  // up and to the left of it by the hotspot offset.
  auto factor = cursorFactor();
  auto size = arrow_->size();
  auto hotspot = arrow_->hotspot();
  auto left = std::floor(static_cast<float>(cursorX_) - hotspot.x() * factor);
  auto top = std::floor(static_cast<float>(cursorY_) - hotspot.y() * factor);
  auto right = std::ceil(static_cast<float>(cursorX_) + (size.width() - hotspot.x()) * factor);
  auto bottom = std::ceil(static_cast<float>(cursorY_) + (size.height() - hotspot.y()) * factor);

  left = std::max(left, 0.0f);
  top = std::max(top, 0.0f);
  if (right <= left || bottom <= top) {
    return {};
  }

  return Rectangle{static_cast<uint32_t>(left), static_cast<uint32_t>(top),
                   static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)}
      .meet({0, 0, output_.width, output_.height});
}

void Scene::setCursor(std::optional<drawing::Icon> icon) {
  damage(cursor());
  arrow_ = std::move(icon);
  damage(cursor());
}

void Scene::hint(const Rectangle &area) {
  if (area == hint_) {
    return;
  }

  damage(hint_);
  hint_ = area;
  damage(hint_);
}

void Scene::drawHint(SkCanvas &canvas, const Rectangle &what) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));

  // A quarter opaque, so the windows it would displace still show through.
  SkPaint fill;
  fill.setColor(SkColorSetA(drawing::opaque(selection_), 0x40));
  canvas.drawRect(drawing::rectangle(hint_), fill);

  auto rule = std::max(1u, pixelsFor(2, output_.scale));
  if (hint_.width <= 2 * rule || hint_.height <= 2 * rule) {
    return;
  }

  SkPaint edge;
  edge.setColor(drawing::opaque(selection_));
  const Rectangle sides[] = {
      {hint_.x, hint_.y, hint_.width, rule},
      {hint_.x, hint_.bottom() - rule, hint_.width, rule},
      {hint_.x, hint_.y + rule, rule, hint_.height - 2 * rule},
      {hint_.right() - rule, hint_.y + rule, rule, hint_.height - 2 * rule},
  };
  for (const auto &side : sides) {
    canvas.drawRect(drawing::rectangle(side), edge);
  }
}

void Scene::placeCursor(int32_t x, int32_t y) {
  if (cursorShown_ && cursorX_ == x && cursorY_ == y) {
    return;
  }

  // Both, since the pixels it vacated changed as much as those it now covers.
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
  if (!arrow_) {
    return;
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  canvas.translate(static_cast<float>(cursorX_), static_cast<float>(cursorY_));
  canvas.scale(cursorFactor(), cursorFactor());
  canvas.translate(-arrow_->hotspot().x(), -arrow_->hotspot().y());
  arrow_->draw(canvas);
}

std::vector<Rectangle> Scene::composite(SkCanvas &canvas) {
  std::vector<Rectangle> shown;

  for (const auto &what : damage_) {
    // The lowest window covering this entire rectangle hides everything below it, so drawing starts
    // there and the background is skipped.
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

    // Only where no window is: a shown window's chrome and content cover its whole frame opaquely,
    // so background filled under one would be drawn over.
    if (background) {
      SkRegion uncovered(
          SkIRect::MakeXYWH(static_cast<int32_t>(what.x), static_cast<int32_t>(what.y),
                            static_cast<int32_t>(what.width), static_cast<int32_t>(what.height)));
      for (const auto &window : windows_) {
        if (window.shown()) {
          uncovered.op(SkIRect::MakeXYWH(static_cast<int32_t>(window.frame.x),
                                         static_cast<int32_t>(window.frame.y),
                                         static_cast<int32_t>(window.frame.width),
                                         static_cast<int32_t>(window.frame.height)),
                       SkRegion::kDifference_Op);
        }
      }

      SkPaint paint;
      paint.setColor(drawing::opaque(background_));
      canvas.drawRegion(uncovered, paint);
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

    if (!hint_.empty()) {
      auto part = hint_.meet(what);
      if (!part.empty()) {
        drawHint(canvas, part);
      }
    }

    // Last, over everything. Any window redrawn under the arrow drew over it, so the arrow is
    // redrawn in every rectangle it overlaps, not only when it moves.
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
