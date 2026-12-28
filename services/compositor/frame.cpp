/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a window is wrapped in
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <drawing/status.h>
#include <icons/window.h>
#include <iterator>
#include <string_view>
#include <vector>

namespace desktop::compositor {
namespace {
uint32_t focusColor(uint32_t inactive, uint32_t active, float focus) {
  if (focus == 0) {
    return inactive;
  }
  if (focus == 1) {
    return active;
  }
  uint32_t result = 0;
  for (unsigned shift : {0u, 8u, 16u}) {
    auto from = static_cast<float>((inactive >> shift) & 0xff);
    auto to = static_cast<float>((active >> shift) & 0xff);
    result |= static_cast<uint32_t>(std::lround(from + (to - from) * focus)) << shift;
  }
  return result;
}

// The caption buttons from the right, which is also the order a narrowing tab keeps them in.
constexpr Part kButtons[] = {Part::kClose, Part::kFullScreen, Part::kFloat};

// An extent as an offset from a position, which is signed: a window can be partly past the left or
// top of its screen, and unsigned arithmetic would wrap there.
constexpr int32_t offset(uint32_t extent) { return static_cast<int32_t>(extent); }

std::optional<drawing::Icon> find(const drawing::Icons *set, std::string_view name) {
  return set ? set->find(name) : std::nullopt;
}

uint32_t atLeastOne(uint32_t value) { return value ? value : 1; }

} // namespace

bool resizes(Part part) {
  return movesLeftEdge(part) || movesRightEdge(part) || movesTopEdge(part) || movesBottomEdge(part);
}

bool movesLeftEdge(Part part) {
  return part == Part::kLeft || part == Part::kTopLeft || part == Part::kBottomLeft;
}

bool movesRightEdge(Part part) {
  return part == Part::kRight || part == Part::kTopRight || part == Part::kBottomRight;
}

bool movesTopEdge(Part part) {
  return part == Part::kTop || part == Part::kTopLeft || part == Part::kTopRight;
}

bool movesBottomEdge(Part part) {
  return part == Part::kBottom || part == Part::kBottomLeft || part == Part::kBottomRight;
}

// The small window caption in the program icon is not a role: it is light because the icon sits at
// the dark end of a caption of the same color, where a caption-colored title bar would be
// invisible.
drawing::Palette Frame::palette() const {
  return drawing::Palette()
      .set("text", drawing::opaque(colors_.text))
      .set("background", drawing::opaque(colors_.highlight));
}

Frame::Frame(uint32_t scale, drawing::Text *title, const drawing::Icons *pictures,
             const ui::Colors &colors)
    : title_(title), colors_(colors), close_(find(pictures, icons::window::kClose)),
      fullScreen_(find(pictures, icons::window::kFullScreen)),
      float_(find(pictures, icons::window::kFloat)),
      program_(find(pictures, icons::window::kProgram)), scale_(scale ? scale : kUnitScale) {
  ring_ =
      static_cast<uint32_t>(drawing::strokePixels(kRing, static_cast<float>(scale_) / kUnitScale));
  border_ = std::max(ring_, pixelsFor(kRing * kRings, scale_));
  // Half the face, rounded down, so at a scale where the face is odd the extra pixel is after the
  // rule, with the tile that draws it.
  before_ = (border_ - ring_) / 2;
  caption_ = atLeastOne(pixelsFor(kCaptionHeight, scale_));
  buttonInset_ = atLeastOne(pixelsFor(kButtonInset, scale_));
  buttonWidth_ = atLeastOne(pixelsFor(kButtonWidth, scale_));
  buttonHeight_ = atLeastOne(pixelsFor(kButtonHeight, scale_));
  padding_ = atLeastOne(pixelsFor(kCaptionPadding, scale_));
  icon_ = atLeastOne(pixelsFor(kIconSize, scale_));
  mark_ = atLeastOne(pixelsFor(kMarkSize, scale_));
  corner_ = atLeastOne(pixelsFor(kCorner, scale_));
  minimumWidth_ = pixelsFor(kMinimumWidth, scale_);
  minimumHeight_ = pixelsFor(kMinimumHeight, scale_);
}

Frame::Insets Frame::insets(const Bounds &frame) const {
  const auto &shared = frame.shared;
  return {shared.left ? border_ - before_ : border_, shared.top ? border_ - before_ : border_,
          shared.right ? before_ : border_, shared.bottom ? before_ : border_};
}

Rectangle Frame::content(const Bounds &frame) const {
  auto inset = insets(frame);
  auto across = inset.left + inset.right;
  auto down = inset.top + inset.bottom + caption_;
  if (frame.width <= across || frame.height <= down) {
    return {};
  }

  return {frame.x + offset(inset.left), frame.y + offset(inset.top + caption_),
          frame.width - across, frame.height - down};
}

Rectangle Frame::around(const Rectangle &content) const {
  if (content.empty()) {
    return {};
  }

  return {content.x - offset(border_), content.y - offset(border_ + caption_),
          content.width + 2 * border_, content.height + 2 * border_ + caption_};
}

Rectangle Frame::captionOf(const Bounds &frame) const {
  auto inset = insets(frame);
  auto across = inset.left + inset.right;
  auto down = inset.top + inset.bottom;
  if (frame.width <= across || frame.height <= down) {
    return {};
  }

  auto height = frame.height - down;
  return {frame.x + offset(inset.left), frame.y + offset(inset.top), frame.width - across,
          height < caption_ ? height : caption_};
}

Rectangle Frame::tabOf(const Bounds &frame, uint32_t tabs, uint32_t index) const {
  auto strip = captionOf(frame);
  if (tabs <= 1 || strip.empty() || index >= tabs) {
    return index == 0 ? strip : Rectangle{};
  }

  // Each edge is placed by the same expression, so neighboring tabs meet exactly and the last ends
  // at the strip's edge.
  auto edge = [&](uint32_t at) {
    return static_cast<uint32_t>((static_cast<uint64_t>(strip.width) * at) / tabs);
  };
  auto left = edge(index);
  return {strip.x + offset(left), strip.y, edge(index + 1) - left, strip.height};
}

Rectangle Frame::buttonOf(const Bounds &frame, Part part, uint32_t tabs, uint32_t index,
                          bool dialog) const {
  auto strip = tabOf(frame, tabs, index);
  auto position = std::find(std::begin(kButtons), std::end(kButtons), part);
  if (position == std::end(kButtons) || (dialog && part != Part::kClose) || strip.empty() ||
      strip.height < buttonHeight_) {
    return {};
  }

  // Preserve the icon on narrow tabs, and the buttons to the right of this one before it.
  auto buttons = static_cast<uint32_t>(position - std::begin(kButtons)) + 1;
  auto taken = buttons * (buttonWidth_ + buttonInset_);
  if (strip.width <= 2 * padding_ + icon_ + taken) {
    return {};
  }

  // Centered in the caption rather than inset from its top, keeping the space above and below equal
  // at scales where the caption is not exactly its nominal height.
  auto top = strip.y + offset((strip.height - buttonHeight_) / 2);
  return {strip.right() - offset(taken), top, buttonWidth_, buttonHeight_};
}

Rectangle Frame::iconOf(const Bounds &frame, uint32_t tabs, uint32_t index) const {
  auto strip = tabOf(frame, tabs, index);
  if (strip.empty() || strip.height < icon_ || strip.width <= padding_ + icon_) {
    return {};
  }

  return {strip.x + offset(padding_), strip.y + offset((strip.height - icon_) / 2), icon_, icon_};
}

std::pair<int32_t, int32_t> Frame::titleRoom(const Bounds &frame, uint32_t tabs, uint32_t index,
                                             bool dialog) const {
  auto strip = tabOf(frame, tabs, index);
  auto icon = iconOf(frame, tabs, index);
  auto left = (icon.empty() ? strip.x : icon.right()) + offset(padding_);
  auto right = strip.right();
  for (auto part : kButtons) {
    auto button = buttonOf(frame, part, tabs, index, dialog);
    if (!button.empty()) {
      right = button.x - offset(padding_);
    }
  }
  return {left, right};
}

Rectangle Frame::markOf(const Bounds &frame, uint32_t tabs, uint32_t index, bool dialog) const {
  auto strip = tabOf(frame, tabs, index);
  auto [left, right] = titleRoom(frame, tabs, index, dialog);
  if (strip.height < mark_ || right - left < offset(2 * mark_ + padding_)) {
    return {};
  }
  return {left, strip.y + offset((strip.height - mark_) / 2), mark_, mark_};
}

Rectangle Frame::menuOf(const Bounds &frame, uint32_t tabs, uint32_t index) const {
  auto icon = iconOf(frame, tabs, index);
  if (icon.empty()) {
    return {};
  }
  auto strip = tabOf(frame, tabs, index);
  return {strip.x, strip.y, std::min(strip.width, 2 * padding_ + icon_), strip.height};
}

Part Frame::hit(const Bounds &frame, int32_t x, int32_t y, uint32_t tabs, uint32_t *tab,
                bool dialog) const {
  auto point = Rectangle{x, y, 1, 1};
  if (frame.meet(point).empty()) {
    return Part::kNone;
  }

  // From the frame's top-left corner, so the comparisons below are within its extent.
  auto column = static_cast<uint32_t>(x - frame.x);
  auto row = static_cast<uint32_t>(y - frame.y);

  // A shared side's part of the splitter grabs the divider as a whole border does, and the tile on
  // the splitter's other side grabs the same divider with the rest.
  auto inset = insets(frame);
  auto left = column < inset.left;
  auto right = column + inset.right >= frame.width;
  auto top = row < inset.top;
  auto bottom = row + inset.bottom >= frame.height;

  if (left || right || top || bottom) {
    // A corner takes priority over its two edges, so it can be dragged diagonally.
    auto nearLeft = column < corner_;
    auto nearRight = column + corner_ >= frame.width;
    auto nearTop = row < corner_;
    auto nearBottom = row + corner_ >= frame.height;

    if (nearTop && nearLeft) {
      return Part::kTopLeft;
    }
    if (nearTop && nearRight) {
      return Part::kTopRight;
    }
    if (nearBottom && nearLeft) {
      return Part::kBottomLeft;
    }
    if (nearBottom && nearRight) {
      return Part::kBottomRight;
    }

    if (left) {
      return Part::kLeft;
    }
    if (right) {
      return Part::kRight;
    }

    return top ? Part::kTop : Part::kBottom;
  }

  if (!captionOf(frame).meet(point).empty()) {
    auto count = tabs ? tabs : 1;
    for (uint32_t index = 0; index < count; ++index) {
      if (tabOf(frame, count, index).meet(point).empty()) {
        continue;
      }

      if (tab != nullptr) {
        *tab = index;
      }
      for (auto part : kButtons) {
        if (!buttonOf(frame, part, count, index, dialog).meet(point).empty()) {
          return part;
        }
      }
      if (!menuOf(frame, count, index).meet(point).empty()) {
        return Part::kMenu;
      }
      return Part::kCaption;
    }

    return Part::kCaption;
  }

  return Part::kContent;
}

void Frame::fill(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip,
                 uint32_t color) const {
  SkPaint paint;
  paint.setColor(drawing::opaque(color));
  canvas.drawRect(drawing::rectangle(what.meet(clip)), paint);
}

void Frame::bevel(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip, uint32_t light,
                  uint32_t dark) const {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(clip));
  drawing::edge(canvas, drawing::rectangle(what), light, dark, ring_);
}

namespace {

// As much of `title` as fits in `room`, with an ellipsis if truncated.
//
// Cut only between the characters a person sees (grapheme clusters), so neither a multi-byte
// sequence nor an accent and its letter, nor a flag, is split.
// Prefixes are measured whole rather than their characters added up, since shaping kerns and joins
// across them; drawing::Text keeps what it has shaped, so a repaint measures nothing new.
std::string_view fitted(drawing::Text &text, std::string_view title, uint32_t room,
                        bool &shortened) {
  shortened = false;
  if (text.measure(title) <= static_cast<int32_t>(room)) {
    return title;
  }

  auto ellipsis = text.measure(std::string_view(Frame::kEllipsis));
  shortened = true;

  // No room even for the ellipsis. An empty caption is better than one suggesting the window is
  // called "...", or a title cut mid-word.
  if (ellipsis > static_cast<int32_t>(room)) {
    return {};
  }
  auto allowed = static_cast<int32_t>(room) - ellipsis;

  auto graphemes = drawing::breaks(title).graphemes;
  std::vector<size_t> ends(graphemes.begin() + 1, graphemes.end());

  // The longest prefix that fits: widths grow with length, so a binary search finds it.
  size_t low = 0;
  size_t high = ends.size();
  while (low < high) {
    auto middle = low + (high - low + 1) / 2;
    if (text.measure(title.substr(0, ends[middle - 1])) <= allowed) {
      low = middle;
    } else {
      high = middle - 1;
    }
  }
  return title.substr(0, low ? ends[low - 1] : 0);
}
} // namespace

std::string Frame::shortened(drawing::Text &face, std::string_view text, uint32_t room) {
  bool cut = false;
  std::string shown(fitted(face, text, room, cut));
  return cut ? shown + kEllipsis : shown;
}

void Frame::paintTitle(SkCanvas &canvas, const Rectangle &where, std::string_view title,
                       uint32_t color, const Rectangle &clip) const {
  auto within = where.meet(clip);
  if (within.empty() || title.empty() || title_ == nullptr) {
    return;
  }

  const auto &metrics = title_->metrics();
  auto ink = static_cast<int32_t>(metrics.ascent + metrics.descent);

  // Centered on the ink rather than the line height, since interline spacing is irrelevant to a
  // single line in a caption bar. The ink is the font's full extent, accents and descenders
  // included, so one that is a pixel taller than the caption, as a 12-unit title is at a few
  // fractional scales, is clipped by the caption rather than not drawn.
  auto baseline = static_cast<int32_t>(where.y) + (static_cast<int32_t>(where.height) - ink) / 2 +
                  static_cast<int32_t>(metrics.ascent);

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(within));

  bool shortened = false;
  auto shown = fitted(*title_, title, where.width, shortened);

  auto pen = title_->draw(canvas, shown, static_cast<int32_t>(where.x),
                          static_cast<int32_t>(baseline), drawing::opaque(color));
  if (shortened) {
    title_->draw(canvas, std::string_view(kEllipsis), pen, static_cast<int32_t>(baseline),
                 drawing::opaque(color));
  }
}

void Frame::paintButton(SkCanvas &canvas, const Rectangle &where, Part part, bool hovered,
                        bool pressed, bool latched, const Rectangle &clip) const {
  if (where.empty()) {
    return;
  }

  // Drawn like the toolkit's push buttons, so frame buttons and in-window buttons look alike: a
  // face fill with a rule at rest, a raise under the pointer and a sink while held, all in one
  // ring, so the button does not move or resize between states. A latched button is sunk on
  // `latched`, as a latched toolbar button is, and on the face while pointed at or held.
  fill(canvas, where, clip, latched && !hovered && !pressed ? colors_.latched : colors_.face);
  if (pressed || latched) {
    bevel(canvas, where, clip, colors_.raiseShadow, colors_.highlight);
  } else if (hovered) {
    bevel(canvas, where, clip, colors_.highlight, colors_.raiseShadow);
  } else {
    bevel(canvas, where, clip, colors_.shadow, colors_.shadow);
  }

  const auto &glyph = part == Part::kFullScreen ? fullScreen_
                      : part == Part::kFloat    ? float_
                                                : close_;
  if (!glyph) {
    return;
  }

  // The glyph cell is its viewBox in logical units, scaled with the display density.
  auto unit = static_cast<float>(scale_) / kUnitScale;
  auto width = glyph->size().width() * unit;
  auto height = glyph->size().height() * unit;
  if (static_cast<float>(where.width) < width || static_cast<float>(where.height) < height) {
    return;
  }

  // A sunk button shifts its glyph down and to the right, which is what makes it look pressed.
  auto shift = pressed || latched ? static_cast<float>(ring_) : 0.0f;
  auto left = where.x + (static_cast<float>(where.width) - width) / 2 + shift;
  auto top = where.y + (static_cast<float>(where.height) - height) / 2 + shift;

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(where.meet(clip)));
  canvas.translate(left, top);
  canvas.scale(unit, unit);
  glyph->drawIn(canvas, SkRect::MakeSize(glyph->size()), palette());
}

void Frame::paintIcon(SkCanvas &canvas, const Rectangle &where, const Rectangle &clip,
                      const drawing::Icon *own) const {
  auto within = where.meet(clip);
  const auto *icon = own ? own : (program_ ? &*program_ : nullptr);
  if (within.empty() || !icon || icon->size().isEmpty()) {
    return;
  }

  // The program's own icon, from its launcher entries, or the generic one, as there is one arrow
  // for every pointer.
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(within));
  canvas.translate(where.x, where.y);
  canvas.scale(where.width / icon->size().width(), where.height / icon->size().height());
  icon->drawIn(canvas, SkRect::MakeSize(icon->size()), palette());
}

void Frame::paintCaption(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome,
                         const Rectangle &clip, float focus) const {
  auto count = chrome.tabs.size() > 1 ? static_cast<uint32_t>(chrome.tabs.size()) : 1u;
  for (uint32_t index = 0; index < count; ++index) {
    paintTab(canvas, frame, chrome, index, clip, focus);
  }
}

void Frame::paintTab(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome, uint32_t index,
                     const Rectangle &clip, float focus) const {
  auto alone = chrome.tabs.size() < 2;
  auto count = alone ? 1u : static_cast<uint32_t>(chrome.tabs.size());
  auto strip = tabOf(frame, count, index);
  if (strip.meet(clip).empty()) {
    return;
  }

  // The tab shown is a caption: a horizontal gradient, showing at a glance which window is focused.
  // The unfocused pair is the same gradient in gray rather than a flat fill, so the two read as one
  // object in two states. A tab waiting behind it is drawn as a control at rest, so the strip reads
  // as one caption with the others beside it, tinted with the selection's row color while it asks
  // for attention.
  auto front = alone || index == chrome.selected;
  uint32_t color = colors_.text;
  if (front) {
    const auto &caption = colors_.caption;
    color = focusColor(caption.inactiveText, caption.activeText, focus);

    // Cache endpoint gradients to avoid reevaluating them on repeated caption redraws.
    // At rest draw one cached gradient; in transition draw inactive, then active with its weight.
    // Blend only the background, so glyphs, icons and buttons are painted once at full sharpness.
    auto active = focus == 1;
    auto image = captionGradient(canvas, strip.width, strip.height, active);
    auto overlay =
        focus > 0 && focus < 1 ? captionGradient(canvas, strip.width, strip.height, true) : nullptr;
    if (image && (!(focus > 0 && focus < 1) || overlay)) {
      canvas.drawImage(image, static_cast<float>(strip.x), static_cast<float>(strip.y));
      if (overlay) {
        SkPaint blend;
        blend.setAlphaf(focus);
        canvas.drawImage(overlay, static_cast<float>(strip.x), static_cast<float>(strip.y),
                         SkSamplingOptions(), &blend);
      }
    } else {
      auto from = focusColor(caption.inactiveStart, caption.activeStart, focus);
      auto to = focusColor(caption.inactiveEnd, caption.activeEnd, focus);
      SkPaint paint;
      const SkPoint points[] = {{strip.x + 0.5f, 0}, {strip.right() - 0.5f, 0}};
      const SkColor4f colors[] = {SkColor4f::FromColor(drawing::opaque(from)),
                                  SkColor4f::FromColor(drawing::opaque(to))};
      paint.setShader(
          SkShaders::LinearGradient(points, SkGradient({colors, SkTileMode::kClamp}, {})));
      canvas.drawRect(drawing::rectangle(strip.meet(clip)), paint);
    }
  } else {
    auto attention = index < chrome.attention.size() && chrome.attention[index];
    fill(canvas, strip, clip, attention ? colors_.selectionRow : colors_.face);
    bevel(canvas, strip, clip, colors_.shadow, colors_.shadow);
  }

  const auto *own = alone                            ? chrome.icon.get()
                    : index < chrome.tabIcons.size() ? chrome.tabIcons[index].get()
                                                     : nullptr;
  paintIcon(canvas, iconOf(frame, count, index), clip, own);

  // The title fits between the icon, or the mark after it, and the buttons, with an ellipsis when
  // shortened.
  auto [left, edge] = titleRoom(frame, count, index, chrome.dialog);
  auto status = alone                            ? chrome.status
                : index < chrome.statuses.size() ? chrome.statuses[index]
                                                 : StatusMark{};
  if (status.state != window::StatusState::kNone) {
    auto mark = markOf(frame, count, index, chrome.dialog);
    if (!mark.empty()) {
      SkAutoCanvasRestore restore(&canvas, true);
      canvas.clipRect(drawing::rectangle(mark.meet(clip)));
      drawing::drawStatus(canvas, drawing::rectangle(mark), status.state, status.progress(), color);
      left = mark.right() + offset(2 * padding_);
    }
  }

  if (edge > left) {
    const auto &title = alone ? chrome.title : chrome.tabs[index];
    paintTitle(canvas, {left, strip.y, static_cast<uint32_t>(edge - left), strip.height}, title,
               color, clip);
  }

  auto mine = chrome.tab == index;
  for (auto part : kButtons) {
    paintButton(canvas, buttonOf(frame, part, count, index, chrome.dialog), part,
                mine && chrome.hovered == part, mine && chrome.pressed == part,
                part == Part::kFloat && chrome.floating, clip);
  }
}

sk_sp<SkImage> Frame::captionGradient(SkCanvas &canvas, uint32_t width, uint32_t height,
                                      bool active) const {
  for (const auto &gradient : gradients_) {
    if (gradient.width == width && gradient.height == height && gradient.active == active) {
      return gradient.image;
    }
  }

  // Made by the canvas, so the image lives where the canvas draws: in memory for a raster canvas,
  // and on the GPU for a GPU one.
  auto surface = canvas.makeSurface(
      canvas.imageInfo().makeWH(static_cast<int>(width), static_cast<int>(height)));
  if (!surface) {
    return nullptr;
  }

  const auto &caption = colors_.caption;
  auto from = active ? caption.activeStart : caption.inactiveStart;
  auto to = active ? caption.activeEnd : caption.inactiveEnd;
  SkPaint paint;
  const SkPoint points[] = {{0.5f, 0}, {static_cast<float>(width) - 0.5f, 0}};
  const SkColor4f colors[] = {SkColor4f::FromColor(drawing::opaque(from)),
                              SkColor4f::FromColor(drawing::opaque(to))};
  paint.setShader(SkShaders::LinearGradient(points, SkGradient({colors, SkTileMode::kClamp}, {})));
  surface->getCanvas()->drawPaint(paint);

  auto image = surface->makeImageSnapshot();
  if (!image) {
    return nullptr;
  }

  if (gradients_.size() == kGradientsKept) {
    gradients_.erase(gradients_.begin());
  }
  gradients_.push_back({width, height, active, image});
  return image;
}

void Frame::paint(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome,
                  const Rectangle &what, float focus) const {
  auto clip = what.meet(frame);
  if (clip.empty()) {
    return;
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(clip));

  // The face-colored grab margin, then a rule along the outer edge of each side the frame rules,
  // the frame's full length so it meets the rules of the sides beside it. The complete border is
  // sized once, so its thickness is independent of the rule's rounding. The client area is never
  // filled here.
  auto inset = insets(frame);
  auto across = inset.left + inset.right;
  auto down = inset.top + inset.bottom;
  if (frame.width <= across || frame.height <= down) {
    fill(canvas, frame, clip, colors_.face);
  } else {
    auto middle = frame.height - down;
    fill(canvas, {frame.x, frame.y, frame.width, inset.top}, clip, colors_.face);
    fill(canvas, {frame.x, frame.bottom() - offset(inset.bottom), frame.width, inset.bottom}, clip,
         colors_.face);
    fill(canvas, {frame.x, frame.y + offset(inset.top), inset.left, middle}, clip, colors_.face);
    fill(canvas,
         {frame.right() - offset(inset.right), frame.y + offset(inset.top), inset.right, middle},
         clip, colors_.face);
  }

  auto rule = std::min({ring_, frame.width, frame.height});
  fill(canvas, {frame.x, frame.y, frame.width, rule}, clip, colors_.shadow);
  fill(canvas, {frame.x, frame.y, rule, frame.height}, clip, colors_.shadow);
  if (!frame.shared.right) {
    fill(canvas, {frame.right() - offset(rule), frame.y, rule, frame.height}, clip, colors_.shadow);
  }
  if (!frame.shared.bottom) {
    fill(canvas, {frame.x, frame.bottom() - offset(rule), frame.width, rule}, clip, colors_.shadow);
  }

  paintCaption(canvas, frame, chrome, clip,
               focus < 0 ? (chrome.active ? 1 : 0) : std::clamp(focus, 0.0f, 1.0f));
}
} // namespace desktop::compositor
