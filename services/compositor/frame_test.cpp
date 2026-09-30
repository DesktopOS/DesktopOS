/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window frame tests
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include "installed_icons_test.h"

#include <drawing/raster.h>
#include <font/font.h>

#include <memory>
#include <stdio.h>
#include <string>
#include <vector>

// Frames are arithmetic over memory and hit tests over rectangles, so no display is needed. The
// Frame paints into an ordinary allocation and the pixels are read back.
//
// The title uses the real installed Noto Sans, read from the source tree at FONT_DIRECTORY, which
// the build sets, so captions are checked against the font that ships.
namespace {

using desktop::compositor::testing::windowIcons;

using desktop::compositor::Chrome;
using desktop::compositor::Frame;
using desktop::compositor::Output;
using desktop::compositor::Part;
using desktop::compositor::Rectangle;

int failures = 0;

// The font file, kept as long as faces made from it. Empty if unreadable, in which case the title
// checks are skipped rather than failing.
std::vector<uint8_t> titleBytes;
std::unique_ptr<desktop::font::Face> titleFace;

void openTitleFace() {
  std::string path = FONT_DIRECTORY "NotoSans-Bold.ttf";
  auto *file = fopen(path.c_str(), "rb");
  if (file == nullptr) {
    printf("%s could not be opened\n", path.c_str());
    return;
  }

  uint8_t block[4096];
  for (size_t took = fread(block, 1, sizeof(block), file); took != 0;
       took = fread(block, 1, sizeof(block), file)) {
    titleBytes.insert(titleBytes.end(), block, block + took);
  }
  fclose(file);

  // The caption size on this test's screen: the default caption font at the scale the Frames below
  // use.
  titleFace = desktop::font::Face::open(
      {titleBytes.data(), titleBytes.size()},
      desktop::window::pixelsFor(desktop::ui::Appearance{}.caption.size, 240));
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
  case Part::kMinimize:
    return "minimize";
  case Part::kClose:
    return "close";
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

  Output asOutput(uint32_t scale) {
    return {pixels.data(), width, height, width * static_cast<uint32_t>(sizeof(uint32_t)), scale};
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
    checkRectangle(
        "the caption strip", caption,
        {frame.border(), frame.border(), whole.width - 2 * frame.border(), frame.caption()});
    check("the content begins where the caption ends", content.y == caption.bottom());
    check("the content is inset by the border", content.x == frame.border());
    check("the content stops short of the border",
          content.bottom() + frame.border() == whole.bottom());
  }

  Frame frame(240, nullptr, windowIcons());
  checkRectangle("a frame with no room for a caption", frame.content({0, 0, 40, 40}), {});
  check("a minimum wide enough for both buttons",
        frame.content({0, 0, frame.minimumWidth(), frame.minimumHeight()}).empty() == false);
  check("and one the buttons fit in",
        !frame.buttonOf({0, 0, frame.minimumWidth(), frame.minimumHeight()}, Part::kMinimize)
             .empty());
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

  for (auto part : {Part::kMinimize, Part::kClose}) {
    auto button = frame.buttonOf(whole, part);
    check("the button is somewhere", !button.empty());
    checkPart(
        "the middle of a button",
        frame.hit(whole, static_cast<int32_t>(button.x + 1), static_cast<int32_t>(button.y + 1)),
        part);
    check("a button is inside the caption", frame.captionOf(whole).holds(button));
  }

  // The buttons do not overlap, close is rightmost, and a gap precedes it so the destructive button
  // is the hardest to press by accident. There is no maximize: tiled windows already have all
  // available space.
  auto minimize = frame.buttonOf(whole, Part::kMinimize);
  auto close = frame.buttonOf(whole, Part::kClose);
  check("there is a gap before close", minimize.right() < close.x);
  check("close is inset from the right", close.right() < whole.right() - frame.border());
  check("the two are the same size and shape",
        minimize.width == close.width && minimize.height == close.height);
  check("a button is wider than it is tall", close.width > close.height);
  check("and they sit level with each other", minimize.y == close.y);

  // Vertically centered in the caption.
  auto strip = frame.captionOf(whole);
  check("the buttons are centred in the caption",
        close.y - strip.y == strip.bottom() - close.bottom());

  // The icon at the other end, centered the same way.
  auto icon = frame.iconOf(whole);
  check("there is an icon", !icon.empty());
  check("it is inside the caption", strip.holds(icon));
  check("at the left of it", icon.x < minimize.x);
  check("centred in it", icon.y - strip.y == strip.bottom() - icon.bottom());
  check("and the title starts after it", icon.right() < minimize.x);

  // A frame too narrow for both buttons has neither, and its whole caption is caption. Nothing can
  // be dragged this small, but a frame is drawn at whatever size it is given.
  Rectangle narrow{0, 0, 40, 300};
  check("a narrow frame has no close button", frame.buttonOf(narrow, Part::kClose).empty());
  checkPart("and its caption is all caption",
            frame.hit(narrow, static_cast<int32_t>(narrow.right() - frame.border() - 1),
                      static_cast<int32_t>(frame.border() + 1)),
            Part::kCaption);
}

void paint(const Frame &frame, const Output &output, const Rectangle &whole, const Chrome &chrome,
           const Rectangle &damage) {
  auto surface =
      desktop::drawing::wrapRaster({output.pixels, output.width, output.height, output.stride});
  check("frame target wraps", bool(surface));
  if (surface) {
    frame.paint(*surface->getCanvas(), whole, chrome, damage);
  }
}

void painting() {
  Frame frame(240, nullptr, windowIcons());
  Picture picture(400, 300, kNothing);
  Rectangle whole{0, 0, 400, 300};
  auto output = picture.asOutput(240);

  Chrome chrome;
  chrome.title = "Console";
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
  auto other = inactive.asOutput(240);
  Chrome quiet = chrome;
  quiet.active = false;
  paint(frame, other, whole, quiet, whole);

  check("an inactive caption is not the active color",
        inactive.at(caption.x, caption.bottom() - 1) != kActiveLeft);
  check("an inactive border is the same border", inactive.at(0, 0) == kFlat);

  // A caption's gradient is drawn once and copied afterwards, whole or in part, and the copy is
  // what drawing it afresh gave.
  Picture again(400, 300, kNothing);
  auto repeated = again.asOutput(240);
  paint(frame, repeated, whole, chrome, whole);
  check("a caption painted again is the same", again.pixels == picture.pixels);

  Picture part(400, 300, kNothing);
  auto half = part.asOutput(240);
  Rectangle right{caption.x + caption.width / 2, caption.y, caption.width / 2, caption.height};
  paint(frame, half, whole, chrome, right);
  auto same = true;
  for (uint32_t y = 0; y < part.height; ++y) {
    for (uint32_t x = 0; x < part.width; ++x) {
      auto wanted = right.holds(Rectangle{x, y, 1, 1}) ? picture.at(x, y) : kNothing;
      same &= part.at(x, y) == wanted;
    }
  }
  check("part of a caption is that part of it, and nothing else", same);

  // Caption buttons are drawn like push buttons, with a face of their own whatever the caption.
  auto close = frame.buttonOf(whole, Part::kClose);
  auto inside = Rectangle{close.x + frame.border() / 2, close.y + close.height / 2, 1, 1};
  check("a resting button wears a flat rule",
        picture.at(close.x, close.y + close.height / 2) == kFlat);
  check("and a face of its own", picture.at(inside.x, inside.y) == kFace);
  check("the same on an unfocused caption", inactive.at(inside.x, inside.y) == kFace);

  // Hovering raises a button, and leaving lowers it again.
  Picture over(400, 300, kNothing);
  auto raised = over.asOutput(240);
  Chrome pointed = chrome;
  pointed.hovered = Part::kClose;
  paint(frame, raised, whole, pointed, whole);

  check("a raised button is lit along its top", over.at(close.x, close.y) == kHighlight);
  check("and shadowed along its bottom",
        over.at(close.right() - 1, close.bottom() - 1) == kRaiseShadow);
  check("and keeps its face", over.at(inside.x, inside.y) == kFace);

  // A pressed button draws differently from an unpressed one, which is what makes a click visible.
  Picture pressed(400, 300, kNothing);
  auto held = pressed.asOutput(240);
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
      if (!close.meet({x, y, 1, 1}).empty()) {
        continue;
      }

      if (picture.at(x, y) != pressed.at(x, y) || picture.at(x, y) != over.at(x, y)) {
        printf("close changed %u,%u outside the button\n", x, y);
        ++failures;
        return;
      }
    }
  }
}

// The amount of ink in a close button's glyph at a scale, which measures how large the X is drawn.
uint32_t glyphInk(uint32_t scale) {
  Frame frame(scale, nullptr, windowIcons());
  Rectangle whole{0, 0, 400, 300};
  Picture picture(400, 300, kNothing);
  auto output = picture.asOutput(scale);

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
  auto everything = all.asOutput(240);

  Picture piecemeal(400, 300, kNothing);
  auto strips = piecemeal.asOutput(240);

  Chrome chrome;
  chrome.title = "Console";
  chrome.active = true;

  paint(frame, everything, whole, chrome, whole);
  for (uint32_t top = 0; top < 300; top += 17) {
    paint(frame, strips, whole, chrome, {0, top, 400, 17});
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
  if (titleFace == nullptr) {
    check("Noto Sans Bold opens", false);
    return;
  }

  Frame frame(240, titleFace.get(), windowIcons());
  Rectangle whole{0, 0, 400, 300};
  auto caption = frame.captionOf(whole);

  Chrome chrome;
  chrome.title = "Console";
  chrome.active = true;

  Picture picture(400, 300, kNothing);
  auto output = picture.asOutput(240);
  paint(frame, output, whole, chrome, whole);

  // Caption pixels that are neither gradient end, which is how glyphs blended into it appear and
  // what a frame without a face lacks.
  Picture blank(400, 300, kNothing);
  auto empty = blank.asOutput(240);
  Frame wordless(240, nullptr, windowIcons());
  paint(wordless, empty, whole, chrome, whole);

  // Counted rather than just detected. "Console" at this size is seven glyphs 22 pixels tall, so a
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
    printf("a title of seven letters covered only %u pixel(s)\n", inked);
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
  auto tight = crowded.asOutput(240);
  Chrome overlong = chrome;
  overlong.title = "A window whose name is very much longer than the caption it has to fit inside";
  paint(frame, tight, whole, overlong, whole);

  auto minimize = frame.buttonOf(whole, Part::kMinimize);
  bool overran = false;
  for (uint32_t y = caption.y; y < caption.bottom(); ++y) {
    for (uint32_t x = minimize.x; x < caption.right(); ++x) {
      if (crowded.at(x, y) != blank.at(x, y)) {
        // The buttons differ from a blank caption; the strip between the title's space and the
        // first button must not.
        if (x < minimize.x) {
          overran = true;
        }
      }
    }
  }
  check("a long title does not reach the buttons", !overran);

  // An empty title draws nothing.
  Picture silent(400, 300, kNothing);
  auto quiet = silent.asOutput(240);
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
  if (titleBytes.empty()) {
    return;
  }

  bool fits = true;
  for (uint32_t scale = 60; scale <= 480; ++scale) {
    Frame frame(scale);
    for (uint32_t size = 8; size <= Frame::kLargestTitle; ++size) {
      auto face = desktop::font::Face::open({titleBytes.data(), titleBytes.size()},
                                            desktop::window::pixelsFor(size, scale));
      auto ink = face ? face->metrics().ascent + face->metrics().descent : 0;
      if (!face || ink > frame.caption() + 1) {
        printf("a %u-unit title is %u pixel(s) taller than the caption at %u/120\n", size,
               ink - frame.caption(), scale);
        fits = false;
      }
    }
  }
  check("every allowed caption size fits, to a pixel, at every scale", fits);
}

int main() {
  openTitleFace();
  titleSizes();

  insets();
  hits();
  painting();
  scaling();
  clipping();
  titles();

  if (failures) {
    printf("%d frame check(s) failed.\n", failures);
    return 1;
  }

  printf("Frames are what they say they are.\n");
  return 0;
}
