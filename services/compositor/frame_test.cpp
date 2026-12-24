/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window frame tests
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include "installed_icons_test.h"

#include <drawing/raster.h>

#include <memory>
#include <stdio.h>
#include <string>
#include <vector>

// Frames are arithmetic over memory and hit tests over rectangles, so no display is needed. The
// Frame paints into an ordinary allocation and the pixels are read back.
//
// The title uses the real Noto Sans, which drawing::installedFonts() reads from the source tree at
// FONT_DIRECTORY on the build machine, so captions are checked against the font that ships.
namespace {

using desktop::compositor::testing::windowIcons;

using desktop::compositor::Chrome;
using desktop::compositor::Frame;
using desktop::compositor::Part;
using desktop::compositor::Rectangle;
using desktop::drawing::Raster;

int failures = 0;

// The caption text: the default caption font at the scale the Frames below use. Null if the tree's
// fonts are unreadable, in which case the title checks fail.
std::unique_ptr<desktop::drawing::Text> titleText;

void openTitleText() {
  titleText = desktop::drawing::Text::open(
      "Noto Sans", true, desktop::window::emPixels(desktop::ui::Appearance{}.caption.size, 240));
}

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void checkRectangle(const char *what, const Rectangle &got, const Rectangle &wanted) {
  if (got != wanted) {
    printf("%s: expected %ux%u at %u,%u, got %ux%u at %u,%u\n", what, wanted.width, wanted.height,
           wanted.x, wanted.y, got.width, got.height, got.x, got.y);
    ++failures;
  }
}

const char *nameOf(Part part) {
  switch (part) {
  case Part::kNone:
    return "none";
  case Part::kContent:
    return "content";
  case Part::kCaption:
    return "caption";
  case Part::kMenu:
    return "menu";
  case Part::kClose:
    return "close";
  case Part::kFullScreen:
    return "fullscreen";
  case Part::kFloat:
    return "float";
  case Part::kLeft:
    return "left";
  case Part::kRight:
    return "right";
  case Part::kTop:
    return "top";
  case Part::kBottom:
    return "bottom";
  case Part::kTopLeft:
    return "top left";
  case Part::kTopRight:
    return "top right";
  case Part::kBottomLeft:
    return "bottom left";
  case Part::kBottomRight:
    return "bottom right";
  }

  return "?";
}

void checkPart(const char *what, Part got, Part wanted) {
  if (got != wanted) {
    printf("%s: expected %s, got %s\n", what, nameOf(wanted), nameOf(got));
    ++failures;
  }
}

// A buffer to paint into. A plain vector, since a Frame only needs somewhere to write.
struct Picture {
  Picture(uint32_t width, uint32_t height, uint32_t color)
      : pixels(static_cast<size_t>(width) * height, color), width(width), height(height) {}

  std::vector<uint32_t> pixels;
  uint32_t width;
  uint32_t height;

  uint32_t at(uint32_t x, uint32_t y) const {
    return pixels[static_cast<size_t>(y) * width + x] & 0xffffff;
  }

  Raster asRaster() {
    return {pixels.data(), width, height, width * static_cast<uint32_t>(sizeof(uint32_t))};
  }
};

// The default appearance, which the Frames below draw with.
constexpr desktop::ui::Colors kColors;
constexpr uint32_t kFace = kColors.face;
constexpr uint32_t kHighlight = kColors.highlight;
constexpr uint32_t kActiveLeft = kColors.caption.activeStart;
// A resting button's flat outline is the toolkit's resting rule, and its raise the toolkit's raise,
// so frame buttons and in-window controls look alike.
constexpr uint32_t kFlat = kColors.shadow;
constexpr uint32_t kRaiseShadow = kColors.raiseShadow;
constexpr uint32_t kLatched = kColors.latched;
constexpr uint32_t kNothing = 0x00123456;

// The client's area, which the frame must not touch.
void checkContentUntouched(const char *what, const Picture &picture, const Rectangle &content) {
  for (uint32_t y = content.y; y < content.bottom(); ++y) {
    for (uint32_t x = content.x; x < content.right(); ++x) {
      if (picture.at(x, y) != kNothing) {
        printf("%s: the frame wrote %06x at %u,%u\n", what, picture.at(x, y), x, y);
        ++failures;
        return;
      }
    }
  }
}

void insets() {
  for (auto scale : {120u, 180u, 240u}) {
    Frame frame(scale, nullptr, windowIcons());
    Rectangle whole{0, 0, 1600, 1200};

    auto content = frame.content(whole);
    check("a frame with room in it has content", !content.empty());
    checkRectangle("the frame around its own content", frame.around(content), whole);

    // The caption sits inside the border with the content directly below it.
    auto caption = frame.captionOf(whole);
    checkRectangle("the caption strip", caption,
                   {static_cast<int32_t>(frame.border()), static_cast<int32_t>(frame.border()),
                    whole.width - 2 * frame.border(), frame.caption()});
    check("the content begins where the caption ends", content.y == caption.bottom());
    check("the content is inset by the border", content.x == frame.border());
    check("the content stops short of the border",
          content.bottom() + frame.border() == whole.bottom());
  }

  Frame frame(240, nullptr, windowIcons());
  checkRectangle("a frame with no room for a caption", frame.content({0, 0, 40, 40}), {});
  check("a minimum wide enough for the button",
        frame.content({0, 0, frame.minimumWidth(), frame.minimumHeight()}).empty() == false);
  check("and one the button fits in",
        !frame.buttonOf({0, 0, frame.minimumWidth(), frame.minimumHeight()}, Part::kClose).empty());
}

void hits() {
  Frame frame(240, nullptr, windowIcons());
  Rectangle whole{100, 50, 800, 600};

  checkPart("outside", frame.hit(whole, 10, 10), Part::kNone);
  checkPart("well inside", frame.hit(whole, 500, 400), Part::kContent);
  checkPart("the caption", frame.hit(whole, 300, 50 + frame.border() + 4), Part::kCaption);

  // Every edge, sampled at its midpoint so no corner grip applies.
  checkPart("the left edge", frame.hit(whole, 101, 350), Part::kLeft);
  checkPart("the right edge", frame.hit(whole, 899, 350), Part::kRight);
  checkPart("the top edge", frame.hit(whole, 500, 51), Part::kTop);
  checkPart("the bottom edge", frame.hit(whole, 500, 649), Part::kBottom);

  // Every corner, sampled inside the border and far enough along the edge that the corner grip, not
  // the edge, applies.
  checkPart("the top left corner", frame.hit(whole, 101, 51), Part::kTopLeft);
  checkPart("the top right corner", frame.hit(whole, 899, 51), Part::kTopRight);
  checkPart("the bottom left corner", frame.hit(whole, 101, 649), Part::kBottomLeft);
  checkPart("the bottom right corner", frame.hit(whole, 899, 649), Part::kBottomRight);
  checkPart("a corner reached along the left edge", frame.hit(whole, 101, 51 + 20), Part::kTopLeft);
  checkPart("a corner reached along the top edge", frame.hit(whole, 101 + 20, 51), Part::kTopLeft);

  auto close = frame.buttonOf(whole, Part::kClose);
  check("the button is somewhere", !close.empty());
  checkPart("the middle of the button",
            frame.hit(whole, static_cast<int32_t>(close.x + 1), static_cast<int32_t>(close.y + 1)),
            Part::kClose);
  check("the button is inside the caption", frame.captionOf(whole).holds(close));
  check("close is inset from the right", close.right() < whole.right() - frame.border());
  check("a button is wider than it is tall", close.width > close.height);
  auto fullScreen = frame.buttonOf(whole, Part::kFullScreen);
  check("fullscreen sits beside Close inside the caption",
        !fullScreen.empty() && frame.captionOf(whole).holds(fullScreen) &&
            fullScreen.right() < close.x && fullScreen.y == close.y);
  checkPart("fullscreen is hit separately from Close",
            frame.hit(whole, static_cast<int32_t>(fullScreen.x + 1),
                      static_cast<int32_t>(fullScreen.y + 1)),
            Part::kFullScreen);
  auto floats = frame.buttonOf(whole, Part::kFloat);
  check("float sits beside Fullscreen inside the caption",
        !floats.empty() && frame.captionOf(whole).holds(floats) && floats.right() < fullScreen.x &&
            floats.y == close.y);
  checkPart(
      "float is hit separately",
      frame.hit(whole, static_cast<int32_t>(floats.x + 1), static_cast<int32_t>(floats.y + 1)),
      Part::kFloat);
  checkRectangle("there is nothing else to press", frame.buttonOf(whole, Part::kCaption), {});

  // Vertically centered in the caption.
  auto strip = frame.captionOf(whole);
  check("the button is centred in the caption",
        close.y - strip.y == strip.bottom() - close.bottom());

  // The icon at the other end, centered the same way.
  auto icon = frame.iconOf(whole);
  check("there is an icon", !icon.empty());
  check("it is inside the caption", strip.holds(icon));
  check("at the left of it", icon.x < close.x);
  check("centred in it", icon.y - strip.y == strip.bottom() - icon.bottom());
  check("and the title starts after it", icon.right() < close.x);

  // Pressing at or around the icon asks for the menu: the caption's height, the padding included.
  auto menu = frame.menuOf(whole);
  check("the icon's press area holds it", menu.holds(icon) && strip.holds(menu));
  check("as tall as the caption", menu.y == strip.y && menu.height == strip.height);
  checkPart("the icon asks for the menu",
            frame.hit(whole, static_cast<int32_t>(icon.x + 1), static_cast<int32_t>(icon.y + 1)),
            Part::kMenu);
  checkPart("as does the padding beside it",
            frame.hit(whole, static_cast<int32_t>(strip.x), static_cast<int32_t>(strip.y)),
            Part::kMenu);
  checkPart("the title after it is caption",
            frame.hit(whole, static_cast<int32_t>(menu.right()), static_cast<int32_t>(icon.y + 1)),
            Part::kCaption);

  // A frame too narrow for the button has none, and its whole caption is caption. Nothing can
  // be dragged this small, but a frame is drawn at whatever size it is given.
  Rectangle narrow{0, 0, 40, 300};
  check("a narrow frame has no close button", frame.buttonOf(narrow, Part::kClose).empty());
  check("a narrow frame has no fullscreen button",
        frame.buttonOf(narrow, Part::kFullScreen).empty());
  check("a narrow frame has no float button", frame.buttonOf(narrow, Part::kFloat).empty());

  // A dialog has only Close, in the same place, and the rest is caption.
  checkRectangle("a dialog's Close is where a window's is",
                 frame.buttonOf(whole, Part::kClose, 1, 0, true), close);
  check("a dialog has no fullscreen button",
        frame.buttonOf(whole, Part::kFullScreen, 1, 0, true).empty());
  check("nor a float button", frame.buttonOf(whole, Part::kFloat, 1, 0, true).empty());
  checkPart("where they would be is caption",
            frame.hit(whole, static_cast<int32_t>(floats.x + 1), static_cast<int32_t>(floats.y + 1),
                      1, nullptr, true),
            Part::kCaption);

  // A narrowing frame loses Float first, keeping the buttons nearer Close.
  Rectangle tight = whole;
  while (tight.width > 0 && !frame.buttonOf(tight, Part::kFloat).empty()) {
    --tight.width;
  }
  check("a frame too narrow for Float keeps Fullscreen",
        !frame.buttonOf(tight, Part::kFullScreen).empty());
  checkPart("and its caption is all caption",
            frame.hit(narrow, static_cast<int32_t>(narrow.right() - frame.border() - 1),
                      static_cast<int32_t>(frame.border() + 1)),
            Part::kCaption);
}

void paint(const Frame &frame, const Raster &output, const Rectangle &whole, const Chrome &chrome,
           const Rectangle &damage) {
  auto surface = desktop::drawing::wrapRaster(output);
  check("frame target wraps", bool(surface));
  if (surface) {
    frame.paint(*surface->getCanvas(), whole, chrome, damage);
  }
}

void painting() {
  Frame frame(240, nullptr, windowIcons());
  Picture picture(400, 300, kNothing);
  Rectangle whole{0, 0, 400, 300};
  auto output = picture.asRaster();

  Chrome chrome;
  chrome.title = "Terminal";
  chrome.active = true;

  paint(frame, output, whole, chrome, whole);

  check("the outer edge is a rule", picture.at(0, 0) == kFlat);
  check("on the far side too", picture.at(399, 299) == kFlat);
  check("the sizing margin is the face", picture.at(4, 150) == kFace);
  check("and it is face all the way to the caption", picture.at(frame.border() - 1, 150) == kFace);

  // A gradient across the whole caption, shown by these two pixels differing.
  auto caption = frame.captionOf(whole);
  check("the caption begins in the active color",
        picture.at(caption.x, caption.bottom() - 1) == kActiveLeft);
  check("and ends somewhere lighter",
        picture.at(caption.right() - 1, caption.bottom() - 1) != kActiveLeft);

  checkContentUntouched("painting a frame", picture, frame.content(whole));

  // An unfocused window uses the other color pair, and nothing else changes.
  Picture inactive(400, 300, kNothing);
  auto other = inactive.asRaster();
  Chrome quiet = chrome;
  quiet.active = false;
  paint(frame, other, whole, quiet, whole);

  check("an inactive caption is not the active color",
        inactive.at(caption.x, caption.bottom() - 1) != kActiveLeft);
  check("an inactive border is the same border", inactive.at(0, 0) == kFlat);

  // A caption's gradient is drawn once and copied afterwards, whole or in part, and the copy is
  // what drawing it afresh gave.
  Picture again(400, 300, kNothing);
  auto repeated = again.asRaster();
  paint(frame, repeated, whole, chrome, whole);
  check("a caption painted again is the same", again.pixels == picture.pixels);

  Picture part(400, 300, kNothing);
  auto half = part.asRaster();
  Rectangle right{caption.x + static_cast<int32_t>(caption.width / 2), caption.y, caption.width / 2,
                  caption.height};
  paint(frame, half, whole, chrome, right);
  auto same = true;
  for (uint32_t y = 0; y < part.height; ++y) {
    for (uint32_t x = 0; x < part.width; ++x) {
      auto wanted = right.holds(Rectangle{static_cast<int32_t>(x), static_cast<int32_t>(y), 1, 1})
                        ? picture.at(x, y)
                        : kNothing;
      same &= part.at(x, y) == wanted;
    }
  }
  check("part of a caption is that part of it, and nothing else", same);

  // Caption buttons are drawn like push buttons, with a face of their own whatever the caption.
  auto close = frame.buttonOf(whole, Part::kClose);
  auto inside = Rectangle{close.x + static_cast<int32_t>(frame.border() / 2),
                          close.y + static_cast<int32_t>(close.height / 2), 1, 1};
  check("a resting button wears a flat rule",
        picture.at(close.x, close.y + close.height / 2) == kFlat);
  check("and a face of its own", picture.at(inside.x, inside.y) == kFace);
  check("the same on an unfocused caption", inactive.at(inside.x, inside.y) == kFace);

  // Hovering raises a button, and leaving lowers it again.
  Picture over(400, 300, kNothing);
  auto raised = over.asRaster();
  Chrome pointed = chrome;
  pointed.hovered = Part::kClose;
  paint(frame, raised, whole, pointed, whole);

  check("a raised button is lit along its top", over.at(close.x, close.y) == kHighlight);
  check("and shadowed along its bottom",
        over.at(close.right() - 1, close.bottom() - 1) == kRaiseShadow);
  check("and keeps its face", over.at(inside.x, inside.y) == kFace);

  // A pressed button draws differently from an unpressed one, which is what makes a click visible.
  Picture pressed(400, 300, kNothing);
  auto held = pressed.asRaster();
  Chrome down = chrome;
  down.pressed = Part::kClose;
  paint(frame, held, whole, down, whole);

  auto changed = false;
  for (uint32_t y = close.y; y < close.bottom() && !changed; ++y) {
    for (uint32_t x = close.x; x < close.right() && !changed; ++x) {
      changed = picture.at(x, y) != pressed.at(x, y);
    }
  }

  check("a pressed close button looks pressed", changed);
  check("and differs from a merely raised one",
        pressed.at(close.x, close.y) != over.at(close.x, close.y));

  // Nothing outside the close button changes in either state: a button changes appearance, never
  // extent.
  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      if (!close.meet({static_cast<int32_t>(x), static_cast<int32_t>(y), 1, 1}).empty()) {
        continue;
      }

      if (picture.at(x, y) != pressed.at(x, y) || picture.at(x, y) != over.at(x, y)) {
        printf("close changed %u,%u outside the button\n", x, y);
        ++failures;
        return;
      }
    }
  }

  // A floating window's float button is latched: sunk on its own color, and on the face while
  // pointed at.
  auto floats = frame.buttonOf(whole, Part::kFloat);
  auto within = Rectangle{floats.x + static_cast<int32_t>(frame.border() / 2),
                          floats.y + static_cast<int32_t>(floats.height / 2), 1, 1};
  check("a tiled window's float button rests", picture.at(within.x, within.y) == kFace);
  Picture latched(400, 300, kNothing);
  auto sunk = latched.asRaster();
  Chrome floating = chrome;
  floating.floating = true;
  paint(frame, sunk, whole, floating, whole);
  check("a floating window's is latched", latched.at(within.x, within.y) == kLatched);
  check("and sunk", latched.at(floats.x, floats.y) == kRaiseShadow);
  check("which leaves Close alone", latched.at(inside.x, inside.y) == kFace);

  Picture latchedOver(400, 300, kNothing);
  auto sunkOver = latchedOver.asRaster();
  floating.hovered = Part::kFloat;
  paint(frame, sunkOver, whole, floating, whole);
  check("pointed at, it keeps the sink", latchedOver.at(floats.x, floats.y) == kRaiseShadow &&
                                             latchedOver.at(within.x, within.y) == kFace);

  // A status is a mark after the icon, and nothing outside it changes.
  auto mark = frame.markOf(whole);
  check("the mark is after the icon", mark.x > frame.iconOf(whole).right());
  Picture marked(400, 300, kNothing);
  auto shown = marked.asRaster();
  Chrome failed = chrome;
  failed.title.clear();
  failed.status.state = desktop::window::StatusState::kFailed;
  paint(frame, shown, whole, failed, whole);
  auto inMark = false;
  auto outside = false;
  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      Rectangle point{static_cast<int32_t>(x), static_cast<int32_t>(y), 1, 1};
      auto differs = picture.at(x, y) != marked.at(x, y);
      (mark.meet(point).empty() ? outside : inMark) |= differs;
    }
  }
  check("a status is drawn", inMark);
  check("inside its mark", !outside);
  check("a tab with no room for it has none", frame.markOf(whole, 8, 0).empty());

  // A dialog draws Close alone: the caption runs on where Fullscreen and Float would be.
  Picture dialog(400, 300, kNothing);
  auto framed = dialog.asRaster();
  Chrome dialogChrome = chrome;
  dialogChrome.dialog = true;
  paint(frame, framed, whole, dialogChrome, whole);
  check("a dialog draws no float button", dialog.at(within.x, within.y) != kFace);
  check("and keeps Close", dialog.at(inside.x, inside.y) == kFace);
}

// The amount of ink in a close button's glyph at a scale, which measures how large the X is drawn.
uint32_t glyphInk(uint32_t scale) {
  Frame frame(scale, nullptr, windowIcons());
  Rectangle whole{0, 0, 400, 300};
  Picture picture(400, 300, kNothing);
  auto output = picture.asRaster();

  Chrome chrome;
  chrome.active = true;
  paint(frame, output, whole, chrome, whole);

  auto close = frame.buttonOf(whole, Part::kClose);
  uint32_t ink = 0;

  // Inside the ring, so the button's own outline is not counted.
  for (uint32_t y = close.y + 2; y + 2 < close.bottom(); ++y) {
    for (uint32_t x = close.x + 2; x + 2 < close.right(); ++x) {
      auto color = picture.at(x, y);
      auto dark = [&](int shift) { return ((color >> shift) & 0xff) < 0x60; };
      ink += dark(16) && dark(8) && dark(0);
    }
  }

  return ink;
}

void scaling() {
  // At 125% the entire three-unit border is four pixels; its outer rule and the close
  // button's rule are one pixel on every side.
  Frame fractional(150);
  check("125% rounds the full border once", fractional.border() == 4);
  Picture picture(400, 300, kNothing);
  auto raster = picture.asRaster();
  Rectangle whole{0, 0, 400, 300};
  Chrome chrome;
  paint(fractional, raster, whole, chrome, whole);
  auto close = fractional.buttonOf(whole, Part::kClose);
  auto cx = close.x + close.width / 2, cy = close.y + close.height / 2;
  check("125% close rules are one pixel",
        picture.at(close.x, cy) == kFlat && picture.at(close.x + 1, cy) == kFace &&
            picture.at(close.right() - 1, cy) == kFlat &&
            picture.at(close.right() - 2, cy) == kFace && picture.at(cx, close.y) == kFlat &&
            picture.at(cx, close.y + 1) == kFace && picture.at(cx, close.bottom() - 1) == kFlat &&
            picture.at(cx, close.bottom() - 2) == kFace);

  // The glyphs are paths, so scale 1.5 draws them at 1.5. A bitmap could only scale by whole
  // numbers, making 1.5 and 2.0 identical.
  auto single = glyphInk(120);
  auto half = glyphInk(180);
  auto twice = glyphInk(240);

  check("there is a glyph at every scale", single > 0);
  check("one and a half draws more ink than one", half > single);
  check("and less than two does", half < twice);
}

void clipping() {
  // Painting a rectangle of a frame writes only that rectangle, so a composite can redraw a strip
  // of the screen rather than a whole window.
  Frame frame(240, nullptr, windowIcons());
  Rectangle whole{0, 0, 400, 300};

  Picture all(400, 300, kNothing);
  auto everything = all.asRaster();

  Picture piecemeal(400, 300, kNothing);
  auto strips = piecemeal.asRaster();

  Chrome chrome;
  chrome.title = "Terminal";
  chrome.active = true;

  paint(frame, everything, whole, chrome, whole);
  for (uint32_t top = 0; top < 300; top += 17) {
    paint(frame, strips, whole, chrome, {0, static_cast<int32_t>(top), 400, 17});
  }

  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      if (all.at(x, y) != piecemeal.at(x, y)) {
        printf("painting in strips differs at %u,%u\n", x, y);
        ++failures;
        return;
      }
    }
  }
}
//////////////////////////////////////////////////////////////
// Titles, the only text in a frame.
//////////////////////////////////////////////////////////////
void titles() {
  if (titleText == nullptr) {
    check("Noto Sans Bold opens", false);
    return;
  }

  Frame frame(240, titleText.get(), windowIcons());
  Rectangle whole{0, 0, 400, 300};
  auto caption = frame.captionOf(whole);

  Chrome chrome;
  chrome.title = "Terminal";
  chrome.active = true;

  Picture picture(400, 300, kNothing);
  auto output = picture.asRaster();
  paint(frame, output, whole, chrome, whole);

  // Caption pixels that are neither gradient end, which is how glyphs blended into it appear and
  // what a frame without a face lacks.
  Picture blank(400, 300, kNothing);
  auto empty = blank.asRaster();
  Frame wordless(240, nullptr, windowIcons());
  paint(wordless, empty, whole, chrome, whole);

  // Counted rather than just detected. "Terminal" at this size is eight glyphs 22 pixels tall, so a
  // face that opened but rasterized nothing (the failure this guards against) would still change a
  // pixel or two and pass a test that only checked for a difference.
  uint32_t inked = 0;
  for (uint32_t y = caption.y; y < caption.bottom(); ++y) {
    for (uint32_t x = caption.x; x < caption.right(); ++x) {
      if (picture.at(x, y) != blank.at(x, y)) {
        ++inked;
      }
    }
  }

  if (inked < 100) {
    printf("a title of eight letters covered only %u pixel(s)\n", inked);
    ++failures;
  }

  // And nowhere else: frames with and without a face differ only inside the caption strip.
  bool elsewhere = false;
  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      auto inside = x >= caption.x && x < caption.right() && y >= caption.y && y < caption.bottom();
      if (!inside && picture.at(x, y) != blank.at(x, y)) {
        elsewhere = true;
      }
    }
  }
  check("and nowhere but the caption", !elsewhere);

  checkContentUntouched("painting a title", picture, frame.content(whole));

  // A title too long for the caption is truncated rather than overlapping the buttons. The rule is
  // checked, not the pixels: drawing stays inside the strip it was given.
  Picture crowded(400, 300, kNothing);
  auto tight = crowded.asRaster();
  Chrome overlong = chrome;
  overlong.title = "A window whose name is very much longer than the caption it has to fit inside";
  paint(frame, tight, whole, overlong, whole);

  // The title's room ends a padding short of the first button, so that strip is untouched.
  auto close = frame.buttonOf(whole, Part::kFloat);
  auto padding = desktop::compositor::pixelsFor(Frame::kCaptionPadding, 240);
  bool overran = false;
  for (uint32_t y = caption.y; y < caption.bottom(); ++y) {
    for (uint32_t x = close.x - padding; x < close.x; ++x) {
      overran |= crowded.at(x, y) != blank.at(x, y);
    }
  }
  check("a long title does not reach the button", !overran);

  // An empty title draws nothing.
  Picture silent(400, 300, kNothing);
  auto quiet = silent.asRaster();
  Chrome unnamed = chrome;
  unnamed.title = "";
  paint(frame, quiet, whole, unnamed, whole);

  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      if (silent.at(x, y) != blank.at(x, y)) {
        printf("an empty title drew something at %u,%u\n", x, y);
        ++failures;
        return;
      }
    }
  }
}
} // namespace

// Every caption size the appearance schema allows fits the caption, to within the one pixel the
// frame clips, at every scale Settings accepts (0.5 to 4). Frame::kLargestTitle is the schema's
// maximum for fonts.caption.size.
void titleSizes() {
  bool fits = true;
  for (uint32_t scale = 60; scale <= 480; ++scale) {
    Frame frame(scale);
    for (uint32_t size = 8; size <= Frame::kLargestTitle; ++size) {
      auto text =
          desktop::drawing::Text::open("Noto Sans", true, desktop::window::emPixels(size, scale));
      auto ink = text ? text->metrics().ascent + text->metrics().descent : 0;
      if (!text || ink > frame.caption() + 1) {
        printf("a %u-unit title is %u pixel(s) taller than the caption at %u/120\n", size,
               ink - frame.caption(), scale);
        fits = false;
      }
    }
  }
  check("every allowed caption size fits, to a pixel, at every scale", fits);
}

// A stack's caption: one tab for each of its windows, each with its own close button, and the one
// shown drawn as the caption.
void tabs() {
  Frame frame(240, nullptr, windowIcons());
  Rectangle whole{0, 0, 1001, 300};
  auto strip = frame.captionOf(whole);

  checkRectangle("one tab is the whole caption", frame.tabOf(whole, 1, 0), strip);
  checkRectangle("as is none", frame.tabOf(whole, 0, 0), strip);
  checkRectangle("and a tab past the end is nothing", frame.tabOf(whole, 3, 3), {});

  // Three tabs divide the strip exactly: each begins where the one before ended, and the last ends
  // with the strip.
  auto first = frame.tabOf(whole, 3, 0);
  auto second = frame.tabOf(whole, 3, 1);
  auto third = frame.tabOf(whole, 3, 2);
  check("the first tab begins with the strip", first.x == strip.x);
  check("each tab begins where the last ended", second.x == first.right());
  check("every one of them", third.x == second.right());
  check("the last ends with the strip", third.right() == strip.right());
  check("they are as tall as the caption", second.y == strip.y && second.height == strip.height);

  // Each tab has its own button and icon, and a point says which tab it is in.
  for (uint32_t index = 0; index < 3; ++index) {
    auto tab = frame.tabOf(whole, 3, index);
    auto close = frame.buttonOf(whole, Part::kClose, 3, index);
    check("each tab has a close button", !close.empty() && tab.holds(close));
    check("and an icon", tab.holds(frame.iconOf(whole, 3, index)));
    auto icon = frame.iconOf(whole, 3, index);
    uint32_t pressed = 99;
    checkPart("a tab's icon asks for its menu",
              frame.hit(whole, static_cast<int32_t>(icon.x + 1), static_cast<int32_t>(icon.y + 1),
                        3, &pressed),
              Part::kMenu);
    check("in its own tab", pressed == index);

    uint32_t found = 99;
    checkPart("a tab's button",
              frame.hit(whole, static_cast<int32_t>(close.x + 1), static_cast<int32_t>(close.y + 1),
                        3, &found),
              Part::kClose);
    check("is in its tab", found == index);

    found = 99;
    checkPart("a tab's title",
              frame.hit(whole, static_cast<int32_t>(tab.x + tab.width / 2),
                        static_cast<int32_t>(tab.y + 1), 3, &found),
              Part::kCaption);
    check("is in its tab too", found == index);
  }

  // The shown tab is the caption; the others are face with a rule, as controls at rest.
  Picture picture(1001, 300, kNothing);
  auto output = picture.asRaster();
  Chrome chrome;
  chrome.active = true;
  chrome.tabs = {"Terminal", "Settings", "Demo"};
  chrome.selected = 1;
  paint(frame, output, whole, chrome, whole);

  check("the shown tab is the caption", picture.at(second.x, second.bottom() - 1) == kActiveLeft);
  check("a waiting tab wears a rule", picture.at(first.x, first.y + first.height / 2) == kFlat);
  check("over a face",
        picture.at(first.x + frame.border(), first.bottom() - frame.border()) == kFace);
  check("as does the last", picture.at(third.right() - 1, third.y + third.height / 2) == kFlat);

  // Pointing at one tab's button raises that button and no other.
  Picture over(1001, 300, kNothing);
  auto raised = over.asRaster();
  Chrome pointed = chrome;
  pointed.hovered = Part::kClose;
  pointed.tab = 2;
  paint(frame, raised, whole, pointed, whole);

  auto lit = frame.buttonOf(whole, Part::kClose, 3, 2);
  auto dark = frame.buttonOf(whole, Part::kClose, 3, 0);
  check("the pointed-at tab's button is raised", over.at(lit.x, lit.y) == kHighlight);
  check("another tab's is not", over.at(dark.x, dark.y) == picture.at(dark.x, dark.y));
}

// Three tiles, one on the left and two stacked on the right, share one splitter on each divider:
// the face, a rule and the face, at 1x one pixel each. Its rules meet in a T, and whichever frame
// is drawn first, the screen is the same.
void splitters() {
  using desktop::compositor::Bounds;
  using desktop::compositor::Sides;

  Frame frame(120, nullptr, windowIcons());
  check("a splitter at 1x is a border wide", frame.border() == 3);
  Bounds left({0, 0, 300, 400}, Sides{.right = true});
  Bounds upper({300, 0, 300, 200}, Sides{.left = true, .bottom = true});
  Bounds lower({300, 200, 300, 200}, Sides{.left = true, .top = true});

  Chrome chrome;
  chrome.title = "Tile";
  auto draw = [&](std::initializer_list<const Bounds *> order) {
    auto picture = std::make_unique<Picture>(600, 400, kNothing);
    auto output = picture->asRaster();
    auto surface = desktop::drawing::wrapRaster(output);
    check("splitter target wraps", bool(surface));
    for (const auto *tile : order) {
      if (surface) {
        frame.paint(*surface->getCanvas(), *tile, chrome, {0, 0, 600, 400});
      }
    }
    return picture;
  };
  auto picture = draw({&left, &upper, &lower});
  check("the splitters do not depend on the order frames are drawn in",
        draw({&lower, &upper, &left})->pixels == picture->pixels);

  checkRectangle("a tile gives the splitter on its right one unit", frame.content(left),
                 {3, static_cast<int32_t>(3 + frame.caption()), 296, 394 - frame.caption()});
  checkRectangle("and the tile on its other side two", frame.content(lower),
                 {302, static_cast<int32_t>(202 + frame.caption()), 295, 195 - frame.caption()});

  check("the content left of the splitter is the client's", picture->at(298, 300) == kNothing);
  check("the splitter begins with the face", picture->at(299, 300) == kFace);
  check("its rule is in the middle", picture->at(300, 300) == kFlat);
  check("and the face follows it", picture->at(301, 300) == kFace);
  check("before the next tile's content", picture->at(302, 300) == kNothing);

  check("a stacked splitter begins with the face", picture->at(450, 199) == kFace);
  check("with the rule in the middle", picture->at(450, 200) == kFlat);
  check("and the face before the caption", picture->at(450, 201) == kFace);
  check("the rule across meets the rule down", picture->at(301, 200) == kFlat);
  check("and stops there", picture->at(299, 200) == kFace);
  check("the screen's top edge is one rule across the splitter",
        picture->at(299, 0) == kFlat && picture->at(300, 0) == kFlat);
  check("as is its bottom", picture->at(299, 399) == kFlat && picture->at(301, 399) == kFlat);

  // Either tile's part of a splitter grabs the divider it shows.
  checkPart("the left tile's part of the splitter", frame.hit(left, 299, 300), Part::kRight);
  checkPart("the right tile's", frame.hit(lower, 300, 300), Part::kLeft);
  checkPart("the face after the rule", frame.hit(lower, 301, 300), Part::kLeft);
  checkPart("the upper tile's part across", frame.hit(upper, 450, 199), Part::kBottom);
  checkPart("the lower tile's", frame.hit(lower, 450, 201), Part::kTop);
  checkPart("the lower tile's corner at the T", frame.hit(lower, 301, 201), Part::kTopLeft);
}

int main() {
  openTitleText();
  titleSizes();

  insets();
  hits();
  painting();
  scaling();
  clipping();
  titles();
  tabs();
  splitters();

  if (failures) {
    printf("%d frame check(s) failed.\n", failures);
    return 1;
  }

  printf("Frames are what they say they are.\n");
  return 0;
}
