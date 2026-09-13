/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What a window is wrapped in
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
#include <font/font.h>
#include <font/utf8.h>
#include <string_view>
#include <ui/theme.h>

namespace desktop::compositor {
namespace {

// The Windows 2000 "Windows Standard" scheme. Named rather than spelt at each use, because a bevel
// is only readable as a bevel when the same four greys appear in the same order every time.
constexpr uint32_t kFace = ui::theme::face;
constexpr uint32_t kHighlight = ui::theme::background;
constexpr uint32_t kShadow = ui::theme::shadow;
constexpr uint32_t kDarkShadow = ui::theme::text;

// A caption is a horizontal gradient, which is what says at a glance which window is being typed
// at. The inactive pair is the same shape in grey rather than a flat fill, so that the two read as
// the same object in two states.
constexpr uint32_t kActiveLeft = ui::theme::accent;
constexpr uint32_t kActiveRight = ui::theme::accentEnd;
constexpr uint32_t kActiveText = 0x00ffffff;
constexpr uint32_t kInactiveLeft = 0x00808080;
constexpr uint32_t kInactiveRight = 0x00c0c0c0;
constexpr uint32_t kInactiveText = 0x00d4d0c8;

// What a caption button wears while the pointer is elsewhere. The same grey the framework's
// controls rest in, so a button on a frame and a button inside a window are the same object.
constexpr uint32_t kFlat = ui::theme::outline;

// The caption of the little window in the icon. Light, because the icon sits at the dark end of a
// caption of its own colour, and a title bar drawn in that is a title bar nobody can see.
constexpr uint32_t kIconCaption = 0x00a6caf0;

// The glyph cell a button's picture is drawn in, in logical units. The eight by seven the bitmaps
// that came before used, so a button at a scale of one is the size it always was -- but the
// pictures are paths now, which is what makes a denser screen draw a larger X rather than a
// blockier one.
constexpr float kGlyphWidth = 8;
constexpr float kGlyphHeight = 7;

// How thick a glyph's line is, in those same units. One number for both, so that close and
// minimize read as one set rather than as two pictures that happen to sit side by side.
constexpr float kGlyphStroke = 1.5f;

// The X, corner to corner of the cell and pulled in by half a stroke so that the ink stays inside
// it.
SkPath closeGlyph() {
  constexpr auto inset = kGlyphStroke / 2;
  return SkPathBuilder()
      .moveTo(inset, inset)
      .lineTo(kGlyphWidth - inset, kGlyphHeight - inset)
      .moveTo(kGlyphWidth - inset, inset)
      .lineTo(inset, kGlyphHeight - inset)
      .detach();
}

// A bar along the bottom of the cell, short of its right edge the way the old bitmap's was.
SkPath minimizeGlyph() {
  constexpr auto y = kGlyphHeight - kGlyphStroke / 2;
  return SkPathBuilder().moveTo(0, y).lineTo(kGlyphWidth - 2, y).detach();
}

// What sits at the left of a caption, in a cell of sixteen logical units. One picture for every
// window, the way there is one arrow for every pointer: which program a window belongs to is not
// something this protocol carries, and an icon that stood for a particular one would be a promise
// nothing here can keep.
//
// A little window drawn as three rectangles. The dark one is the whole of it and the two over it
// leave its outline and the rule under its caption as the margin they do not cover.
constexpr float kIconCell = 16;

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

Frame::Frame(uint32_t scale, desktop::font::Face *title)
    : title_(title), text_(title ? std::make_unique<drawing::Text>(*title) : nullptr),
      scale_(scale ? scale : kUnitScale) {
  ring_ = atLeastOne(pixelsFor(kRing, scale_));
  border_ = ring_ * kRings;
  caption_ = atLeastOne(pixelsFor(kCaptionHeight, scale_));
  buttonInset_ = atLeastOne(pixelsFor(kButtonInset, scale_));
  buttonWidth_ = atLeastOne(pixelsFor(kButtonWidth, scale_));
  buttonHeight_ = atLeastOne(pixelsFor(kButtonHeight, scale_));
  closeGap_ = atLeastOne(pixelsFor(kCloseGap, scale_));
  padding_ = atLeastOne(pixelsFor(kCaptionPadding, scale_));
  icon_ = atLeastOne(pixelsFor(kIconSize, scale_));
  corner_ = atLeastOne(pixelsFor(kCorner, scale_));
  minimumWidth_ = pixelsFor(kMinimumWidth, scale_);
  minimumHeight_ = pixelsFor(kMinimumHeight, scale_);
}

Rectangle Frame::content(const Rectangle &frame) const {
  auto taken = 2 * border_;
  if (frame.width <= taken || frame.height <= taken + caption_) {
    return {};
  }

  return {frame.x + border_, frame.y + border_ + caption_, frame.width - taken,
          frame.height - taken - caption_};
}

Rectangle Frame::around(const Rectangle &content) const {
  if (content.empty() || content.x < border_ || content.y < border_ + caption_) {
    return {};
  }

  return {content.x - border_, content.y - border_ - caption_, content.width + 2 * border_,
          content.height + 2 * border_ + caption_};
}

Rectangle Frame::captionOf(const Rectangle &frame) const {
  if (frame.width <= 2 * border_ || frame.height <= 2 * border_) {
    return {};
  }

  auto height = frame.height - 2 * border_;
  return {frame.x + border_, frame.y + border_, frame.width - 2 * border_,
          height < caption_ ? height : caption_};
}

Rectangle Frame::buttonOf(const Rectangle &frame, Part part) const {
  auto strip = captionOf(frame);
  if (strip.empty() || strip.height < buttonHeight_) {
    return {};
  }

  // Room for both or neither. One button where there should be two is a caption whose close is
  // somewhere different from every other window's.
  auto reach = buttonInset_ + closeGap_ + 2 * buttonWidth_;
  if (strip.width <= reach) {
    return {};
  }

  // Centred in the caption rather than inset from its top, which is what keeps the two units above
  // and below equal at every scale the caption is not exactly the height its metric asks for.
  auto top = strip.y + (strip.height - buttonHeight_) / 2;
  auto close = strip.right() - buttonInset_ - buttonWidth_;

  switch (part) {
  case Part::kClose:
    return {close, top, buttonWidth_, buttonHeight_};

  // With a gap before close, which is what makes the one button with consequences the one hardest
  // to press by accident.
  case Part::kMinimize:
    return {close - closeGap_ - buttonWidth_, top, buttonWidth_, buttonHeight_};
  default:
    return {};
  }
}

Rectangle Frame::iconOf(const Rectangle &frame) const {
  auto strip = captionOf(frame);
  if (strip.empty() || strip.height < icon_ || strip.width <= padding_ + icon_) {
    return {};
  }

  return {strip.x + padding_, strip.y + (strip.height - icon_) / 2, icon_, icon_};
}

Part Frame::hit(const Rectangle &frame, int32_t x, int32_t y) const {
  if (x < 0 || y < 0) {
    return Part::kNone;
  }

  auto point = Rectangle{static_cast<uint32_t>(x), static_cast<uint32_t>(y), 1, 1};
  if (frame.meet(point).empty()) {
    return Part::kNone;
  }

  auto column = static_cast<uint32_t>(x);
  auto row = static_cast<uint32_t>(y);

  auto left = column < frame.x + border_;
  auto right = column >= frame.right() - border_;
  auto top = row < frame.y + border_;
  auto bottom = row >= frame.bottom() - border_;

  if (left || right || top || bottom) {
    // A corner beats the two edges it is made of, because a grip that resized only one of them
    // would be a corner nobody could pull diagonally.
    auto nearLeft = column < frame.x + corner_;
    auto nearRight = column + corner_ >= frame.right();
    auto nearTop = row < frame.y + corner_;
    auto nearBottom = row + corner_ >= frame.bottom();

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
    for (auto button : {Part::kClose, Part::kMinimize}) {
      if (!buttonOf(frame, button).meet(point).empty()) {
        return button;
      }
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
  if (what.width <= ring_ || what.height <= ring_) {
    return;
  }

  fill(canvas, {what.x, what.y, what.width, ring_}, clip, light);
  fill(canvas, {what.x, what.y, ring_, what.height}, clip, light);
  fill(canvas, {what.x, what.bottom() - ring_, what.width, ring_}, clip, dark);
  fill(canvas, {what.right() - ring_, what.y, ring_, what.height}, clip, dark);
}

namespace {

// As much of `title` as fits in `room`, with an ellipsis when that is not all of it.
//
// Whole codepoints, because half of a multi-byte sequence is not a character: the loop advances by
// what the decoder took rather than by a byte. Nothing is measured twice -- the width of what has
// been kept is carried along -- which matters because a title is remeasured on every repaint of the
// caption.
std::string_view fitted(desktop::font::Face &face, std::string_view title, uint32_t room,
                        bool &shortened) {
  shortened = false;
  if (desktop::font::measure(face, title) <= room) {
    return title;
  }

  auto ellipsis = desktop::font::measure(face, std::string_view(Frame::kEllipsis));
  shortened = true;

  // No room even for the ellipsis, so there is nothing honest to draw. Better an empty caption than
  // one that says a window is called "..." -- and better than the old behaviour, which was to stop
  // mid-word and leave the reader to guess whether that was the name.
  if (ellipsis > room) {
    return {};
  }

  auto allowed = room - ellipsis;
  uint32_t width = 0;
  size_t kept = 0;

  for (size_t offset = 0; offset < title.size();) {
    auto start = offset;
    auto advance = face.advance(desktop::font::next(title, offset));
    if (width + advance > allowed) {
      kept = start;
      break;
    }
    width += advance;
    kept = offset;
  }

  return title.substr(0, kept);
}
} // namespace

void Frame::paintTitle(SkCanvas &canvas, const Rectangle &where, const Chrome &chrome,
                       const Rectangle &clip) const {
  auto within = where.meet(clip);
  if (within.empty() || chrome.title.empty() || title_ == nullptr) {
    return;
  }

  const auto &metrics = title_->metrics();
  auto ink = metrics.ascent + metrics.descent;
  if (where.height < ink) {
    return;
  }

  // Centred on the ink rather than on the line height: the gap a designer puts between two lines
  // of a paragraph has nothing to say about where one line sits in a caption bar.
  auto baseline = where.y + (where.height - ink) / 2 + metrics.ascent;
  auto colour = chrome.active ? kActiveText : kInactiveText;

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(within));

  bool shortened = false;
  auto shown = fitted(*title_, chrome.title, where.width, shortened);

  auto pen = text_->draw(canvas, shown, static_cast<int32_t>(where.x),
                         static_cast<int32_t>(baseline), drawing::opaque(colour));
  if (shortened) {
    text_->draw(canvas, std::string_view(kEllipsis), pen, static_cast<int32_t>(baseline),
                drawing::opaque(colour));
  }
}

void Frame::paintButton(SkCanvas &canvas, const Rectangle &where, Part part, const Chrome &chrome,
                        const Rectangle &clip) const {
  if (where.empty()) {
    return;
  }

  // Minimize has nowhere to go: there is no taskbar for a window to become an entry in. It is drawn
  // like close anyway -- a button drawn differently from its neighbour reads as broken rather than
  // as honest.
  auto pressed = chrome.pressed == part;

  // Nothing is filled. The caption's gradient runs behind the buttons the way it runs behind the
  // title, so all a button is made of is its edge and its glyph: a flat rule while the pointer is
  // elsewhere, and a bevel in the same ring once it arrives. Both occupy one ring, so a button
  // neither moves nor changes size between the three states.
  if (pressed) {
    bevel(canvas, where, clip, kShadow, kHighlight);
  } else if (chrome.hovered == part) {
    bevel(canvas, where, clip, kHighlight, kShadow);
  } else {
    bevel(canvas, where, clip, kFlat, kFlat);
  }

  auto unit = static_cast<float>(scale_) / kUnitScale;
  auto width = kGlyphWidth * unit;
  auto height = kGlyphHeight * unit;
  if (static_cast<float>(where.width) < width || static_cast<float>(where.height) < height) {
    return;
  }

  // A pressed button carries its glyph down and to the right with it, which is the whole of what
  // makes one look pressed rather than merely differently outlined.
  auto shift = pressed ? static_cast<float>(ring_) : 0.0f;
  auto left = where.x + (static_cast<float>(where.width) - width) / 2 + shift;
  auto top = where.y + (static_cast<float>(where.height) - height) / 2 + shift;

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(where.meet(clip)));
  canvas.translate(left, top);
  canvas.scale(unit, unit);

  // Everything below is in the cell's own units, which is what the scale above is for: the stroke
  // included, so one number describes how thick a glyph's line is at every density.
  SkPaint paint;
  paint.setAntiAlias(true);
  paint.setColor(drawing::opaque(kDarkShadow));
  paint.setStyle(SkPaint::kStroke_Style);
  paint.setStrokeWidth(kGlyphStroke);
  canvas.drawPath(part == Part::kMinimize ? minimizeGlyph() : closeGlyph(), paint);
}

void Frame::paintIcon(SkCanvas &canvas, const Rectangle &where, const Rectangle &clip) const {
  auto within = where.meet(clip);
  if (within.empty()) {
    return;
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(within));
  canvas.translate(where.x, where.y);
  canvas.scale(where.width / kIconCell, where.height / kIconCell);

  SkPaint paint;
  paint.setAntiAlias(true);
  auto plate = [&](float left, float top, float right, float bottom, uint32_t color) {
    paint.setColor(drawing::opaque(color));
    canvas.drawRect(SkRect::MakeLTRB(left, top, right, bottom), paint);
  };

  plate(2, 2, 14, 14, kDarkShadow);
  plate(3, 3, 13, 5, kIconCaption);
  plate(3, 6, 13, 13, kHighlight);
}

void Frame::paintCaption(SkCanvas &canvas, const Rectangle &frame, const Chrome &chrome,
                         const Rectangle &clip) const {
  auto strip = captionOf(frame);
  if (strip.meet(clip).empty()) {
    return;
  }

  auto from = chrome.active ? kActiveLeft : kInactiveLeft;
  auto to = chrome.active ? kActiveRight : kInactiveRight;
  auto within = strip.meet(clip);

  SkPaint paint;
  const SkPoint points[] = {{strip.x + 0.5f, 0}, {strip.right() - 0.5f, 0}};
  const SkColor4f colors[] = {SkColor4f::FromColor(drawing::opaque(from)),
                              SkColor4f::FromColor(drawing::opaque(to))};
  paint.setShader(SkShaders::LinearGradient(points, SkGradient({colors, SkTileMode::kClamp}, {})));
  canvas.drawRect(drawing::rectangle(within), paint);

  auto icon = iconOf(frame);
  paintIcon(canvas, icon, clip);

  // Titles fit between the icon and buttons, with an ellipsis when shortened.
  auto left = (icon.empty() ? strip.x : icon.right()) + padding_;
  auto edge = strip.right();

  if (auto first = buttonOf(frame, Part::kMinimize); !first.empty()) {
    edge = first.x > padding_ ? first.x - padding_ : first.x;
  }

  if (edge > left) {
    paintTitle(canvas, {left, strip.y, edge - left, strip.height}, chrome, clip);
  }
}

void Frame::paint(SkCanvas &canvas, const Rectangle &frame, const Chrome &chrome,
                  const Rectangle &what) const {
  auto clip = what.meet(frame);
  if (clip.empty()) {
    return;
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(clip));

  // Outside in: a raised outer edge, a raised inner one, and two rings of face which are the margin
  // there is to take hold of. Nothing separates the frame from the caption -- a rule around it
  // would box the caption in, and what is drawn around the client is the client's to draw.
  bevel(canvas, frame, clip, kHighlight, kDarkShadow);

  Rectangle inner{frame.x + ring_, frame.y + ring_, frame.width - 2 * ring_,
                  frame.height - 2 * ring_};
  bevel(canvas, inner, clip, kFace, kShadow);

  Rectangle margin{inner.x + ring_, inner.y + ring_, inner.width - 2 * ring_,
                   inner.height - 2 * ring_};
  bevel(canvas, margin, clip, kFace, kFace);

  Rectangle rule{margin.x + ring_, margin.y + ring_, margin.width - 2 * ring_,
                 margin.height - 2 * ring_};
  bevel(canvas, rule, clip, kFace, kFace);

  paintCaption(canvas, frame, chrome, clip);

  for (auto part : {Part::kMinimize, Part::kClose}) {
    paintButton(canvas, buttonOf(frame, part), part, chrome, clip);
  }
}
} // namespace desktop::compositor
