/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window frame tests
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"

#include <stdio.h>
#include <vector>

// A frame is arithmetic over memory and a hit test over a rectangle, so neither needs a display.
// The Frame paints into an ordinary allocation here and the pixels are read back.
namespace {

using desktop::compositor::Chrome;
using desktop::compositor::Frame;
using desktop::compositor::Output;
using desktop::compositor::Part;
using desktop::compositor::Rectangle;

int failures = 0;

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
  case Part::kMaximize:
    return "maximize";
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

// Somewhere to paint. A plain vector: what a Frame needs is somewhere to write, and it does not
// have to come from a display.
struct Picture {
  Picture(uint32_t width, uint32_t height, uint32_t color)
      : pixels(static_cast<size_t>(width) * height, color), width(width), height(height) {}

  std::vector<uint32_t> pixels;
  uint32_t width;
  uint32_t height;

  uint32_t at(uint32_t x, uint32_t y) const { return pixels[static_cast<size_t>(y) * width + x]; }

  Output asOutput(uint32_t scale) {
    return {pixels.data(), width, height, width * static_cast<uint32_t>(sizeof(uint32_t)), scale};
  }
};

constexpr uint32_t kFace = 0x00d4d0c8;
constexpr uint32_t kHighlight = 0x00ffffff;
constexpr uint32_t kDarkShadow = 0x00000000;
constexpr uint32_t kActiveCaption = 0x000a246a;
constexpr uint32_t kNothing = 0x00123456;

// What is left over is the client's, and the frame must not have touched a pixel of it.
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
    Frame frame(scale);
    Rectangle whole{0, 0, 1600, 1200};

    auto content = frame.content(whole);
    check("a frame with room in it has content", !content.empty());
    checkRectangle("the frame around its own content", frame.around(content), whole);

    // The caption sits inside the border and the content below it, with nothing between them.
    auto caption = frame.captionOf(whole);
    checkRectangle(
        "the caption strip", caption,
        {frame.border(), frame.border(), whole.width - 2 * frame.border(), frame.caption()});
    check("the content begins where the caption ends", content.y == caption.bottom());
    check("the content is inset by the border", content.x == frame.border());
    check("the content stops short of the border",
          content.bottom() + frame.border() == whole.bottom());
  }

  Frame frame(240);
  checkRectangle("a frame with no room for a caption", frame.content({0, 0, 40, 40}), {});
  check("a minimum wide enough for the three buttons",
        frame.content({0, 0, frame.minimumWidth(), frame.minimumHeight()}).empty() == false);
  check("and one the buttons fit in",
        !frame.buttonOf({0, 0, frame.minimumWidth(), frame.minimumHeight()}, Part::kMinimize)
             .empty());
}

void hits() {
  Frame frame(240);
  Rectangle whole{100, 50, 800, 600};

  checkPart("outside", frame.hit(whole, 10, 10), Part::kNone);
  checkPart("well inside", frame.hit(whole, 500, 400), Part::kContent);
  checkPart("the caption", frame.hit(whole, 300, 50 + frame.border() + 4), Part::kCaption);

  // Every edge, taken at its middle so no corner grip reaches it.
  checkPart("the left edge", frame.hit(whole, 101, 350), Part::kLeft);
  checkPart("the right edge", frame.hit(whole, 899, 350), Part::kRight);
  checkPart("the top edge", frame.hit(whole, 500, 51), Part::kTop);
  checkPart("the bottom edge", frame.hit(whole, 500, 649), Part::kBottom);

  // And every corner, taken inside the border but far enough along the edge that it is the grip
  // rather than the edge answering.
  checkPart("the top left corner", frame.hit(whole, 101, 51), Part::kTopLeft);
  checkPart("the top right corner", frame.hit(whole, 899, 51), Part::kTopRight);
  checkPart("the bottom left corner", frame.hit(whole, 101, 649), Part::kBottomLeft);
  checkPart("the bottom right corner", frame.hit(whole, 899, 649), Part::kBottomRight);
  checkPart("a corner reached along the left edge", frame.hit(whole, 101, 51 + 20), Part::kTopLeft);
  checkPart("a corner reached along the top edge", frame.hit(whole, 101 + 20, 51), Part::kTopLeft);

  for (auto part : {Part::kMinimize, Part::kMaximize, Part::kClose}) {
    auto button = frame.buttonOf(whole, part);
    check("the button is somewhere", !button.empty());
    checkPart(
        "the middle of a button",
        frame.hit(whole, static_cast<int32_t>(button.x + 1), static_cast<int32_t>(button.y + 1)),
        part);
    check("a button is inside the caption", frame.captionOf(whole).holds(button));
  }

  // The three do not overlap, close is the rightmost of them, and the gap is before close alone --
  // which is what makes the one button with consequences the one hardest to press by accident.
  auto minimize = frame.buttonOf(whole, Part::kMinimize);
  auto maximize = frame.buttonOf(whole, Part::kMaximize);
  auto close = frame.buttonOf(whole, Part::kClose);
  check("minimize and maximize touch", minimize.right() == maximize.x);
  check("and there is a gap before close", maximize.right() < close.x);
  check("close is inset from the right", close.right() < whole.right() - frame.border());
  check("the three are the same size and shape",
        minimize.width == close.width && minimize.height == close.height);
  check("a button is wider than it is tall", close.width > close.height);
  check("and they sit level with each other", minimize.y == close.y && maximize.y == close.y);

  // Level in the caption, with as much above them as below.
  auto strip = frame.captionOf(whole);
  check("the buttons are centred in the caption",
        close.y - strip.y == strip.bottom() - close.bottom());

  // And the icon at the other end, centred the same way.
  auto icon = frame.iconOf(whole);
  check("there is an icon", !icon.empty());
  check("it is inside the caption", strip.holds(icon));
  check("at the left of it", icon.x < minimize.x);
  check("centred in it", icon.y - strip.y == strip.bottom() - icon.bottom());
  check("and the title starts after it", icon.right() < minimize.x);

  // A frame too narrow for three buttons has none, and every point in its caption is the caption.
  // Nothing may be dragged this small, but a frame is drawn for whatever it is given.
  Rectangle narrow{0, 0, 120, 300};
  check("a narrow frame has no close button", frame.buttonOf(narrow, Part::kClose).empty());
  checkPart("and its caption is all caption",
            frame.hit(narrow, static_cast<int32_t>(narrow.right() - frame.border() - 1),
                      static_cast<int32_t>(frame.border() + 1)),
            Part::kCaption);
}

void painting() {
  Frame frame(240);
  Picture picture(400, 300, kNothing);
  Rectangle whole{0, 0, 400, 300};
  auto output = picture.asOutput(240);

  Chrome chrome;
  chrome.title = "Console";
  chrome.active = true;

  frame.paint(output, whole, chrome, whole);

  check("the outer edge is the highlight", picture.at(0, 0) == kHighlight);
  check("the far edge is the dark shadow", picture.at(399, 299) == kDarkShadow);
  check("the sizing margin is the face", picture.at(4, 150) == kFace);
  check("and it is face all the way to the caption", picture.at(frame.border() - 1, 150) == kFace);

  // One colour across the whole of it, which is what the caption of the machine this is drawn after
  // was. A gradient is what would make these two pixels differ.
  auto caption = frame.captionOf(whole);
  check("the caption begins in the active colour",
        picture.at(caption.x, caption.bottom() - 1) == kActiveCaption);
  check("and ends in the same one",
        picture.at(caption.right() - 1, caption.bottom() - 1) == kActiveCaption);

  checkContentUntouched("painting a frame", picture, frame.content(whole));

  // A window that is not the one being typed at is drawn in the other pair, and nothing else about
  // it changes.
  Picture inactive(400, 300, kNothing);
  auto other = inactive.asOutput(240);
  Chrome quiet = chrome;
  quiet.active = false;
  frame.paint(other, whole, quiet, whole);

  check("an inactive caption is not the active colour",
        inactive.at(caption.x, caption.bottom() - 1) != kActiveCaption);
  check("an inactive border is the same border", inactive.at(0, 0) == kHighlight);

  // A pressed button is drawn differently from one that is not, which is the whole of what makes a
  // click visible.
  Picture pressed(400, 300, kNothing);
  auto held = pressed.asOutput(240);
  Chrome down = chrome;
  down.pressed = Part::kClose;
  frame.paint(held, whole, down, whole);

  auto close = frame.buttonOf(whole, Part::kClose);
  auto changed = false;
  for (uint32_t y = close.y; y < close.bottom() && !changed; ++y) {
    for (uint32_t x = close.x; x < close.right() && !changed; ++x) {
      changed = picture.at(x, y) != pressed.at(x, y);
    }
  }

  check("a pressed close button looks pressed", changed);

  // And nothing outside the close button moved with it.
  for (uint32_t y = 0; y < 300; ++y) {
    for (uint32_t x = 0; x < 400; ++x) {
      if (!close.meet({x, y, 1, 1}).empty()) {
        continue;
      }

      if (picture.at(x, y) != pressed.at(x, y)) {
        printf("pressing close changed %u,%u outside the button\n", x, y);
        ++failures;
        return;
      }
    }
  }
}

void clipping() {
  // Painting a rectangle of a frame writes that rectangle and nothing else, which is what lets a
  // composite redraw a strip of the screen rather than a whole window.
  Frame frame(240);
  Rectangle whole{0, 0, 400, 300};

  Picture all(400, 300, kNothing);
  auto everything = all.asOutput(240);

  Picture piecemeal(400, 300, kNothing);
  auto strips = piecemeal.asOutput(240);

  Chrome chrome;
  chrome.title = "Console";
  chrome.active = true;

  frame.paint(everything, whole, chrome, whole);
  for (uint32_t top = 0; top < 300; top += 17) {
    frame.paint(strips, whole, chrome, {0, top, 400, 17});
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
} // namespace

int main() {
  insets();
  hits();
  painting();
  clipping();

  if (failures) {
    printf("%d frame check(s) failed.\n", failures);
    return 1;
  }

  printf("Frames are what they say they are.\n");
  return 0;
}
