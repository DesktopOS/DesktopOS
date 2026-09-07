/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What a window is wrapped in
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include <font/font.h>
#include <font/utf8.h>
#include <string_view>

namespace desktop::compositor {
namespace {

// The Windows 2000 "Windows Standard" scheme. Named rather than spelt at each use, because a bevel
// is only readable as a bevel when the same four greys appear in the same order every time.
constexpr uint32_t kFace = 0x00d4d0c8;
constexpr uint32_t kHighlight = 0x00ffffff;
constexpr uint32_t kShadow = 0x00808080;
constexpr uint32_t kDarkShadow = 0x00000000;

// A caption is a horizontal gradient, which is what says at a glance which window is being typed
// at. The inactive pair is the same shape in grey rather than a flat fill, so that the two read as
// the same object in two states.
constexpr uint32_t kActiveLeft = 0x000a246a;
constexpr uint32_t kActiveRight = 0x00a6caf0;
constexpr uint32_t kActiveText = 0x00ffffff;
constexpr uint32_t kInactiveLeft = 0x00808080;
constexpr uint32_t kInactiveRight = 0x00c0c0c0;
constexpr uint32_t kInactiveText = 0x00d4d0c8;

// The caption of the little window in the icon. Light, because the icon sits at the dark end of a
// caption of its own colour, and a title bar drawn in that is a title bar nobody can see.
constexpr uint32_t kIconCaption = 0x00a6caf0;

// The button glyphs, kept as the pictures they are rather than as bitmaps somebody has to decode to
// read -- the same way the cursor is kept in scene.cpp. Eight columns each; a space is what the
// button's own face shows through.
constexpr uint32_t kArtWidth = 8;

constexpr const char *kCloseArt[] = {
    "XX    XX", //
    " XX  XX ", //
    "  XXXX  ", //
    "   XX   ", //
    "  XXXX  ", //
    " XX  XX ", //
    "XX    XX", //
};

constexpr const char *kMinimizeArt[] = {
    "        ", //
    "        ", //
    "        ", //
    "        ", //
    "        ", //
    "XXXXXX  ", //
    "XXXXXX  ", //
};

constexpr const char *kMaximizeArt[] = {
    "XXXXXXXX", //
    "XXXXXXXX", //
    "X      X", //
    "X      X", //
    "X      X", //
    "X      X", //
    "XXXXXXXX", //
};

// What sits at the left of a caption. One picture for every window, the way there is one arrow for
// every pointer: which program a window belongs to is not something this protocol carries, and an
// icon that stood for a particular one would be a promise nothing here can keep. `o` is the
// outline, `c` the caption of the little window and `w` its client.
constexpr const char *kIconArt[] = {
    "                ", //
    "                ", //
    "  oooooooooooo  ", //
    "  occcccccccco  ", //
    "  occcccccccco  ", //
    "  oooooooooooo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  owwwwwwwwwwo  ", //
    "  oooooooooooo  ", //
    "                ", //
    "                ", //
};

constexpr uint32_t kIconWidth = 16;

// Two overlapping windows, which is what a maximized one offers instead: the button says what
// pressing it does rather than what the window is.
constexpr const char *kRestoreArt[] = {
    "  XXXXXX", //
    "  XXXXXX", //
    "  X    X", //
    "XXXXXX X", //
    "XXXXXX X", //
    "X    XXX", //
    "X    X  ", //
    "XXXXXX  ", //
};

// One column of a horizontal gradient. Each channel apart, because a gradient blended as one number
// is a gradient that carries the red into the green.
uint32_t blend(uint32_t from, uint32_t to, uint32_t step, uint32_t steps) {
  if (steps <= 1) {
    return from;
  }

  uint32_t mixed = 0;
  for (uint32_t shift = 0; shift < 24; shift += 8) {
    auto start = (from >> shift) & 0xffu;
    auto end = (to >> shift) & 0xffu;
    auto value = start + ((end - start) * static_cast<int64_t>(step)) / (steps - 1);
    mixed |= static_cast<uint32_t>(value) << shift;
  }

  return mixed;
}

uint32_t atLeastOne(uint32_t value) { return value ? value : 1; }

// One row of what is being drawn into. Named because every painter here walks rows, and the cast is
// the same three lines each time.
uint32_t *rowAt(const Output &into, uint32_t y) {
  return reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(into.pixels) +
                                      static_cast<size_t>(y) * into.stride);
}
} // namespace

bool resizes(Part part) {
  switch (part) {
  case Part::kLeft:
  case Part::kRight:
  case Part::kTop:
  case Part::kBottom:
  case Part::kTopLeft:
  case Part::kTopRight:
  case Part::kBottomLeft:
  case Part::kBottomRight:
    return true;
  default:
    return false;
  }
}

Frame::Frame(uint32_t scale, desktop::font::Face *title)
    : title_(title), scale_(scale ? scale : kUnitScale) {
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
  art_ = atLeastOne((scale_ + kUnitScale / 2) / kUnitScale);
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

  // Room for all three or none of them. Two buttons where there should be three is a caption whose
  // close is somewhere different from every other window's.
  auto reach = buttonInset_ + closeGap_ + 3 * buttonWidth_;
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

  // Minimize and maximize touch, and the gap is before close alone. That is what makes the one
  // button with consequences the one hardest to press by accident.
  case Part::kMaximize:
    return {close - closeGap_ - buttonWidth_, top, buttonWidth_, buttonHeight_};
  case Part::kMinimize:
    return {close - closeGap_ - 2 * buttonWidth_, top, buttonWidth_, buttonHeight_};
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
    for (auto button : {Part::kClose, Part::kMaximize, Part::kMinimize}) {
      if (!buttonOf(frame, button).meet(point).empty()) {
        return button;
      }
    }

    return Part::kCaption;
  }

  return Part::kContent;
}

void Frame::fill(const Output &into, const Rectangle &what, const Rectangle &clip,
                 uint32_t color) const {
  auto within = what.meet(clip);
  if (within.empty() || into.pixels == nullptr) {
    return;
  }

  for (uint32_t line = 0; line < within.height; ++line) {
    auto *pixels = rowAt(into, within.y + line);
    for (uint32_t offset = 0; offset < within.width; ++offset) {
      pixels[within.x + offset] = color;
    }
  }
}

void Frame::bevel(const Output &into, const Rectangle &what, const Rectangle &clip, uint32_t light,
                  uint32_t dark) const {
  if (what.width <= ring_ || what.height <= ring_) {
    return;
  }

  fill(into, {what.x, what.y, what.width, ring_}, clip, light);
  fill(into, {what.x, what.y, ring_, what.height}, clip, light);
  fill(into, {what.x, what.bottom() - ring_, what.width, ring_}, clip, dark);
  fill(into, {what.right() - ring_, what.y, ring_, what.height}, clip, dark);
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

void Frame::paintTitle(const Output &into, const Rectangle &where, const Chrome &chrome,
                       const Rectangle &clip) const {
  auto within = where.meet(clip);
  if (within.empty() || chrome.title.empty() || into.pixels == nullptr || title_ == nullptr) {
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

  desktop::font::Target target{into.pixels, into.width, into.height, into.stride};

  bool shortened = false;
  auto shown = fitted(*title_, chrome.title, where.width, shortened);

  auto pen = desktop::font::draw(target, *title_, shown, static_cast<int32_t>(where.x),
                                 static_cast<int32_t>(baseline), colour, within);
  if (shortened) {
    desktop::font::draw(target, *title_, std::string_view(kEllipsis), pen,
                        static_cast<int32_t>(baseline), colour, within);
  }
}

void Frame::paintButton(const Output &into, const Rectangle &where, Part part, const Chrome &chrome,
                        const Rectangle &clip) const {
  if (where.empty()) {
    return;
  }

  // Minimize has nowhere to go: there is no taskbar for a window to become an entry in. It is drawn
  // like the other two anyway -- the caption of a window with one button missing, or with one drawn
  // differently from its neighbours, reads as broken rather than as honest.
  auto pressed = chrome.pressed == part;

  fill(into, where, clip, kFace);

  if (pressed) {
    bevel(into, where, clip, kShadow, kFace);
    bevel(into,
          {where.x + ring_, where.y + ring_, where.width - 2 * ring_, where.height - 2 * ring_},
          clip, kDarkShadow, kFace);
  } else {
    bevel(into, where, clip, kHighlight, kDarkShadow);
    bevel(into,
          {where.x + ring_, where.y + ring_, where.width - 2 * ring_, where.height - 2 * ring_},
          clip, kFace, kShadow);
  }

  const char *const *art = kCloseArt;
  uint32_t rows = sizeof(kCloseArt) / sizeof(kCloseArt[0]);

  if (part == Part::kMinimize) {
    art = kMinimizeArt;
    rows = sizeof(kMinimizeArt) / sizeof(kMinimizeArt[0]);
  } else if (part == Part::kMaximize && chrome.maximized) {
    art = kRestoreArt;
    rows = sizeof(kRestoreArt) / sizeof(kRestoreArt[0]);
  } else if (part == Part::kMaximize) {
    art = kMaximizeArt;
    rows = sizeof(kMaximizeArt) / sizeof(kMaximizeArt[0]);
  }

  auto height = rows * art_;
  auto width = kArtWidth * art_;
  if (where.width < width || where.height < height) {
    return;
  }

  // A pressed button carries its glyph down and to the right with it, which is the whole of what
  // makes one look pressed rather than merely differently outlined.
  auto shift = pressed ? ring_ : 0;
  auto left = where.x + (where.width - width) / 2 + shift;
  auto top = where.y + (where.height - height) / 2 + shift;

  auto stamp = [&](uint32_t originX, uint32_t originY, uint32_t color) {
    for (uint32_t line = 0; line < height; ++line) {
      auto row = originY + line;
      if (row < clip.y || row >= clip.bottom()) {
        continue;
      }

      auto *pixels = rowAt(into, row);
      const auto *line_art = art[line / art_];

      for (uint32_t offset = 0; offset < width; ++offset) {
        auto column = originX + offset;
        if (column < clip.x || column >= clip.right() || line_art[offset / art_] != 'X') {
          continue;
        }

        pixels[column] = color;
      }
    }
  };

  stamp(left, top, kDarkShadow);
}

void Frame::paintIcon(const Output &into, const Rectangle &where, const Rectangle &clip) const {
  if (where.empty()) {
    return;
  }

  auto rows = static_cast<uint32_t>(sizeof(kIconArt) / sizeof(kIconArt[0]));
  auto factor = where.height / rows;
  if (factor == 0) {
    return;
  }

  auto left = where.x + (where.width - kIconWidth * factor) / 2;
  auto top = where.y + (where.height - rows * factor) / 2;

  for (uint32_t line = 0; line < rows * factor; ++line) {
    auto row = top + line;
    if (row < clip.y || row >= clip.bottom()) {
      continue;
    }

    auto *pixels = rowAt(into, row);
    const auto *art = kIconArt[line / factor];

    for (uint32_t offset = 0; offset < kIconWidth * factor; ++offset) {
      auto column = left + offset;
      if (column < clip.x || column >= clip.right()) {
        continue;
      }

      switch (art[offset / factor]) {
      case 'o':
        pixels[column] = kDarkShadow;
        break;
      case 'c':
        pixels[column] = kIconCaption;
        break;
      case 'w':
        pixels[column] = kHighlight;
        break;
      default:
        break;
      }
    }
  }
}

void Frame::paintCaption(const Output &into, const Rectangle &frame, const Chrome &chrome,
                         const Rectangle &clip) const {
  auto strip = captionOf(frame);
  if (strip.meet(clip).empty()) {
    return;
  }

  auto from = chrome.active ? kActiveLeft : kInactiveLeft;
  auto to = chrome.active ? kActiveRight : kInactiveRight;
  auto within = strip.meet(clip);

  for (uint32_t offset = 0; offset < within.width; ++offset) {
    auto column = within.x + offset;
    fill(into, {column, strip.y, 1, strip.height}, clip,
         blend(from, to, column - strip.x, strip.width));
  }

  auto icon = iconOf(frame);
  paintIcon(into, icon, clip);

  // The title runs from whatever is at the left -- the icon, or the caption's own margin when there
  // is no room for one -- to where the leftmost button starts, and is cut off rather than shortened
  // with an ellipsis: a name that does not fit is a window too narrow to say much either way.
  auto left = (icon.empty() ? strip.x : icon.right()) + padding_;
  auto edge = strip.right();

  if (auto first = buttonOf(frame, Part::kMinimize); !first.empty()) {
    edge = first.x > padding_ ? first.x - padding_ : first.x;
  }

  if (edge > left) {
    paintTitle(into, {left, strip.y, edge - left, strip.height}, chrome, clip);
  }
}

void Frame::paint(const Output &into, const Rectangle &frame, const Chrome &chrome,
                  const Rectangle &what) const {
  auto clip = what.meet(frame).meet({0, 0, into.width, into.height});
  if (clip.empty() || into.pixels == nullptr) {
    return;
  }

  // Outside in: a raised outer edge, a raised inner one, and two rings of face which are the margin
  // there is to take hold of. Nothing separates the frame from the caption -- a rule around it
  // would box the caption in, and what is drawn around the client is the client's to draw.
  bevel(into, frame, clip, kHighlight, kDarkShadow);

  Rectangle inner{frame.x + ring_, frame.y + ring_, frame.width - 2 * ring_,
                  frame.height - 2 * ring_};
  bevel(into, inner, clip, kFace, kShadow);

  Rectangle margin{inner.x + ring_, inner.y + ring_, inner.width - 2 * ring_,
                   inner.height - 2 * ring_};
  bevel(into, margin, clip, kFace, kFace);

  Rectangle rule{margin.x + ring_, margin.y + ring_, margin.width - 2 * ring_,
                 margin.height - 2 * ring_};
  bevel(into, rule, clip, kFace, kFace);

  paintCaption(into, frame, chrome, clip);

  for (auto part : {Part::kMinimize, Part::kMaximize, Part::kClose}) {
    paintButton(into, buttonOf(frame, part), part, chrome, clip);
  }
}
} // namespace desktop::compositor
