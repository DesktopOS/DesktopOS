/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositing tests
 *   Desktop Core Program
 **********************************************************/
#include "installed_icons_test.h"
#include "scene.h"

#include <stdio.h>
#include <vector>

// What a screen is made of is arithmetic over memory, and arithmetic over memory needs no display
// to check. The Scene composites into an ordinary allocation here and the pixels are read back.
namespace {

using desktop::compositor::testing::arrow;
using desktop::compositor::testing::windowIcons;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void checkValue(const char *what, unsigned long got, unsigned long wanted) {
  if (got != wanted) {
    printf("%s: expected %lu, got %lu\n", what, wanted, got);
    ++failures;
  }
}

void checkRectangle(const char *what, const desktop::compositor::Rectangle &got,
                    const desktop::compositor::Rectangle &wanted) {
  if (got != wanted) {
    printf("%s: expected %ux%u at %u,%u, got %ux%u at %u,%u\n", what, wanted.width, wanted.height,
           wanted.x, wanted.y, got.width, got.height, got.x, got.y);
    ++failures;
  }
}

// A screen, and a picture to put on it. Both are plain vectors: what a Scene needs is somewhere to
// write and somewhere to read, and neither has to come from a display.
struct Picture {
  Picture(uint32_t width, uint32_t height, uint32_t color)
      : pixels(static_cast<size_t>(width + 7) * height, color), width(width), height(height) {}

  std::vector<uint32_t> pixels;
  uint32_t width;
  uint32_t height;

  uint32_t at(uint32_t x, uint32_t y) const {
    return pixels[static_cast<size_t>(y) * (width + 7) + x] & 0xffffff;
  }
  void put(uint32_t x, uint32_t y, uint32_t color) {
    pixels[static_cast<size_t>(y) * (width + 7) + x] = color;
  }

  uint32_t stride() const { return (width + 7) * static_cast<uint32_t>(sizeof(uint32_t)); }

  desktop::compositor::Output asOutput(uint32_t scale) {
    return {pixels.data(), width, height, stride(), scale};
  }

  desktop::compositor::Buffer asBuffer(uint32_t scale) const {
    return {pixels.data(), width, height, stride(), scale};
  }
};

// How many pixels of the screen hold a color, which is the cheapest way to say "this covered
// exactly what it should have".
size_t count(const Picture &screen, uint32_t color) {
  size_t found = 0;
  for (uint32_t y = 0; y < screen.height; ++y) {
    for (uint32_t x = 0; x < screen.width; ++x) {
      if (screen.at(x, y) == color) {
        ++found;
      }
    }
  }

  return found;
}

// What Windows 2000 puts behind everything, which is the Scene's own default.
constexpr uint32_t kBackground = 0x003a6ea5;
constexpr uint32_t kRed = 0x00ff0000;
constexpr uint32_t kGreen = 0x0000ff00;
constexpr uint32_t kBlue = 0x000000ff;
constexpr uint32_t kNothing = 0x00777777;
void scaledDamage() {
  for (uint32_t scale : {120u, 150u, 180u, 240u}) {
    Picture incremental(97, 83, 0x00123456);
    Picture reference(97, 83, 0x00123456);
    Picture content(13, 9, 0x00765432);
    desktop::compositor::Scene partial, complete;
    partial.attach(incremental.asOutput(scale), nullptr, windowIcons());
    partial.setCursor(arrow());
    complete.attach(reference.asOutput(scale), nullptr, windowIcons());
    complete.setCursor(arrow());
    desktop::compositor::Rectangle destination{3, 5, desktop::window::pixelsFor(21, scale),
                                               desktop::window::pixelsFor(19, scale)};
    for (auto *scene : {&partial, &complete}) {
      scene->place(1, destination, destination);
      scene->show(1, content.asBuffer(scale));
      (void)scene->composite();
    }
    for (uint32_t y = 0; y < content.height; ++y) {
      for (uint32_t x = 0; x < content.width; ++x) {
        content.put(x, y, 0x00402080 + x * 131 + y * 73);
        partial.damageWindow(1, {x, y, 1, 1});
        complete.damage({0, 0, reference.width, reference.height});
        (void)partial.composite();
        (void)complete.composite();
        check("scaled partial damage matches full composition",
              incremental.pixels == reference.pixels);
      }
    }
    for (uint32_t y = 0; y < incremental.height; ++y) {
      for (uint32_t x = incremental.width; x < incremental.width + 7; ++x) {
        check("composition preserves row padding", incremental.at(x, y) == 0x00123456);
      }
    }
    for (uint32_t y = 0; y < content.height; ++y) {
      for (uint32_t x = content.width; x < content.width + 7; ++x) {
        check("composition leaves source padding untouched", content.at(x, y) == 0x00765432);
      }
    }
  }
}
} // namespace

int main() {
  scaledDamage();
  using desktop::compositor::Buffer;
  using desktop::compositor::kUnitScale;
  using desktop::compositor::logicalFor;
  using desktop::compositor::pixelsFor;
  using desktop::compositor::Rectangle;
  using desktop::compositor::Scene;

  // The scale arithmetic. Rounded up one way and down the other, so that a logical size always
  // fits in the pixels it came from and a window is never half a pixel short of its own screen.
  checkValue("1.0 of 1280", pixelsFor(1280, 120), 1280);
  checkValue("2.0 of 1280", pixelsFor(1280, 240), 2560);
  checkValue("1.5 of 1280", pixelsFor(1280, 180), 1920);
  checkValue("1.25 of 1281", pixelsFor(1281, 150), 1602);
  checkValue("a scale that does not divide", pixelsFor(101, 125), 106);
  checkValue("2560 pixels at 2.0", logicalFor(2560, 240), 1280);
  checkValue("2561 pixels at 2.0", logicalFor(2561, 240), 1280);
  checkValue("1920 pixels at 1.5", logicalFor(1920, 180), 1280);
  checkValue("a scale of nothing", logicalFor(1920, 0), 0);

  // Rectangles.
  {
    Rectangle whole{0, 0, 100, 100};
    Rectangle part{10, 10, 20, 20};
    Rectangle apart{200, 200, 10, 10};

    checkRectangle("a rectangle met with one holding it", part.meet(whole), part);
    checkRectangle("two that do not meet", part.meet(apart), Rectangle{});
    checkRectangle("an overlap", Rectangle{0, 0, 20, 20}.meet(Rectangle{10, 10, 20, 20}),
                   Rectangle{10, 10, 10, 10});
    checkRectangle("a join", part.join(apart), Rectangle{10, 10, 200, 200});
    checkRectangle("a join with an empty one", part.join(Rectangle{}), part);
    check("holding", whole.holds(part));
    check("not holding", !part.holds(whole));
    check("an empty rectangle is held by nothing", !whole.holds(Rectangle{50, 50, 0, 10}));
  }

  // Attaching damages the whole screen: a framebuffer this has not written to cannot be assumed to
  // hold what it held.
  {
    Picture screen(64, 32, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());

    check("a new screen is dirty", scene.dirty());
    auto shown = scene.composite();
    checkValue("one rectangle for the whole screen", shown.size(), 1);
    checkRectangle("and it is the whole screen", shown[0], Rectangle{0, 0, 64, 32});
    checkValue("painted with the background", count(screen, kBackground), 64u * 32);
    check("and it is clean again", !scene.dirty());
    checkValue("compositing nothing shows nothing", scene.composite().size(), 0);
  }

  // One window filling the screen, which is the case the console takes.
  {
    Picture screen(64, 32, kNothing);
    Picture red(64, 32, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();

    checkValue("a window covering the screen", count(screen, kRed), 64u * 32);
    checkValue("leaves no background", count(screen, kBackground), 0);
  }

  // A window smaller than the screen leaves the rest to the compositor. Something has to own the
  // strip a layout did not cover, and it is not the window.
  {
    Picture screen(64, 32, kNothing);
    Picture green(32, 16, kGreen);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{8, 4, 32, 16}, Rectangle{8, 4, 32, 16});
    scene.show(1, green.asBuffer(kUnitScale));
    (void)scene.composite();

    checkValue("the window", count(screen, kGreen), 32u * 16);
    checkValue("and the screen around it", count(screen, kBackground), 64u * 32 - 32u * 16);
    checkValue("in the right place", screen.at(8, 4), kGreen);
    check("and not beside it", screen.at(7, 4) == kBackground);
    check("or below it", screen.at(8, 20) == kBackground);
  }

  // Two windows, the newer on top, and what happens when it goes away. Uncovering is a redraw out
  // of the buffer the compositor kept, not a question put to the client.
  {
    Picture screen(64, 32, kNothing);
    Picture red(64, 32, kRed);
    Picture blue(16, 16, kBlue);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, red.asBuffer(kUnitScale));
    scene.place(2, Rectangle{0, 0, 16, 16}, Rectangle{0, 0, 16, 16});
    scene.show(2, blue.asBuffer(kUnitScale));
    (void)scene.composite();

    checkValue("the window on top", count(screen, kBlue), 16u * 16);
    checkValue("and what is left of the one under it", count(screen, kRed), 64u * 32 - 16u * 16);

    scene.forget(2);
    check("losing a window is a change", scene.dirty());
    auto shown = scene.composite();
    checkValue("the rectangle it left", shown.size(), 1);
    checkRectangle("is where it was", shown[0], Rectangle{0, 0, 16, 16});
    checkValue("and the window under it comes back", count(screen, kRed), 64u * 32);
  }

  // A window with no buffer yet is not drawn and does not hide what is under it. A window exists
  // from createWindow and is visible from its first commit.
  {
    Picture screen(64, 32, kNothing);
    Picture red(64, 32, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, red.asBuffer(kUnitScale));
    scene.place(2, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    (void)scene.composite();

    checkValue("a window that has not committed shows nothing", count(screen, kRed), 64u * 32);
  }

  // And the frame around it is drawn once there is. The damage that placed a window is spent while
  // there is nothing to draw, so a window's first buffer is what marks its chrome; the commit that
  // carries it says only which of the content's pixels changed.
  {
    Picture screen(64, 32, kNothing);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());

    Rectangle frame{0, 0, 64, 32};
    auto content = scene.frame().content(frame);
    Picture red(content.width, content.height, kRed);

    scene.place(1, frame, content);
    (void)scene.composite();
    checkValue("a window nothing has committed to draws no chrome", count(screen, kBackground),
               64u * 32);

    scene.show(1, red.asBuffer(kUnitScale));
    check("a first buffer is a change to the screen", scene.dirty());

    auto shown = scene.composite();
    checkValue("which is the whole of the window", shown.size(), 1);
    checkRectangle("frame and all", shown[0], frame);
    checkValue("so the content is drawn", count(screen, kRed), content.width * content.height);
    checkValue("and nothing of the background is left", count(screen, kBackground), 0);

    // A second buffer is not: what changed is what the commit said changed.
    scene.show(1, red.asBuffer(kUnitScale));
    check("a later buffer is not", !scene.dirty());
  }

  // A window given content of another size keeps its buffer unscaled until the client commits one
  // for the new size: cropped when it shrank, and the face colour where it grew.
  {
    constexpr uint32_t kFace = 0x00d4d0c8;
    Picture screen(64, 32, kNothing);
    Picture red(32, 16, kRed);
    Picture green(48, 24, kGreen);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 32, 16}, Rectangle{0, 0, 32, 16});
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();

    scene.place(1, Rectangle{0, 0, 48, 24}, Rectangle{0, 0, 48, 24});
    (void)scene.composite();
    checkValue("a grown window keeps its buffer at its size", count(screen, kRed), 32u * 16);
    checkValue("and the rest of it is the face", count(screen, kFace), 48u * 24 - 32u * 16);

    scene.damageWindow(1, Rectangle{0, 0, 32, 16});
    checkRectangle("its damage is not scaled", scene.composite().at(0), Rectangle{0, 0, 32, 16});

    scene.show(1, green.asBuffer(kUnitScale));
    auto shown = scene.composite();
    checkValue("a buffer for the new size is the whole window's change", shown.size(), 1);
    checkRectangle("all of it", shown[0], Rectangle{0, 0, 48, 24});
    checkValue("and fills it", count(screen, kGreen), 48u * 24);
    checkValue("with no face left", count(screen, kFace), 0);

    scene.place(1, Rectangle{0, 0, 16, 8}, Rectangle{0, 0, 16, 8});
    (void)scene.composite();
    checkValue("a shrunk window crops its buffer", count(screen, kGreen), 16u * 8);
    checkValue("rather than squeezing it", count(screen, kBackground), 64u * 32 - 16u * 8);
  }

  // Damage in a window's own pixels reaches the screen where that window is.
  {
    Picture screen(64, 32, kNothing);
    Picture red(32, 16, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{8, 4, 32, 16}, Rectangle{8, 4, 32, 16});
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();

    red.put(2, 3, kGreen);
    scene.damageWindow(1, Rectangle{2, 3, 1, 1});
    auto shown = scene.composite();
    checkValue("one rectangle for one pixel", shown.size(), 1);
    checkRectangle("offset by where the window is", shown[0], Rectangle{10, 7, 1, 1});
    checkValue("and the pixel changed", screen.at(10, 7), kGreen);

    // Clipped to the screen rather than refused: a caller that rounded a rectangle outward should
    // not have to have got the arithmetic exactly right.
    scene.damageWindow(1, Rectangle{0, 0, 1000, 1000});
    shown = scene.composite();
    checkValue("damage past the edge is clipped", shown.size(), 1);
    checkRectangle("to the screen", shown[0], Rectangle{8, 4, 56, 28});

    scene.damageWindow(99, Rectangle{0, 0, 4, 4});
    check("damage to a window nothing placed", !scene.dirty());
  }

  // A buffer shown for content of another size is scaled to fill it. This is what a client that
  // could not draw at the scale it was told gets shown as until the right frame arrives.
  {
    Picture screen(64, 32, kNothing);
    Picture small(2, 2, kRed);
    small.put(0, 0, kGreen);

    Scene scene;
    scene.attach(screen.asOutput(240), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, small.asBuffer(kUnitScale));
    (void)scene.composite();

    checkValue("the top left quarter", count(screen, kGreen), 32u * 16);
    checkValue("and the rest of it", count(screen, kRed), 64u * 32 - 32u * 16);
    checkValue("the first pixel", screen.at(0, 0), kGreen);
    checkValue("the last pixel of that quarter", screen.at(31, 15), kGreen);
    checkValue("and the one after it", screen.at(32, 15), kRed);

    // Damage in the buffer's pixels covers every screen pixel it reaches, rounded outward.
    small.put(1, 1, kBlue);
    scene.damageWindow(1, Rectangle{1, 1, 1, 1});
    auto shown = scene.composite();
    checkValue("one rectangle", shown.size(), 1);
    checkRectangle("covering the quarter that pixel became", shown[0], Rectangle{32, 16, 32, 16});
    checkValue("and it was drawn", screen.at(63, 31), kBlue);
  }

  // Damage collapses rather than growing without bound. A frame is cheaper to over-copy than to
  // describe, and the alternative is a flush per entry.
  {
    Picture screen(256, 256, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    (void)scene.composite();

    for (uint32_t index = 0; index < Scene::kMaximumDamage; ++index) {
      scene.damage(Rectangle{index, index, 1, 1});
    }

    auto shown = scene.composite();
    checkValue("up to the cap they are kept apart", shown.size(), Scene::kMaximumDamage);

    for (uint32_t index = 0; index <= Scene::kMaximumDamage; ++index) {
      scene.damage(Rectangle{index * 2, index * 2, 1, 1});
    }

    shown = scene.composite();
    checkValue("past it they become one", shown.size(), 1);
    checkRectangle("holding them all", shown[0],
                   Rectangle{0, 0, static_cast<uint32_t>(Scene::kMaximumDamage) * 2 + 1,
                             static_cast<uint32_t>(Scene::kMaximumDamage) * 2 + 1});

    // A rectangle already inside one that is marked is not a second rectangle.
    scene.damage(Rectangle{0, 0, 100, 100});
    scene.damage(Rectangle{10, 10, 10, 10});
    shown = scene.composite();
    checkValue("damage already covered", shown.size(), 1);

    // And one entirely off the screen is not damage at all.
    scene.damage(Rectangle{1000, 1000, 10, 10});
    check("damage off the screen", !scene.dirty());
  }

  // Moving a window damages what it left as well as what it took.
  {
    Picture screen(64, 32, kNothing);
    Picture red(16, 16, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 16, 16}, Rectangle{0, 0, 16, 16});
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();

    scene.place(1, Rectangle{32, 0, 16, 16}, Rectangle{32, 0, 16, 16});
    auto shown = scene.composite();
    checkValue("two rectangles for a move", shown.size(), 2);
    checkValue("what it left is background", screen.at(0, 0), kBackground);
    checkValue("and what it took is the window", screen.at(32, 0), kRed);

    // Placing it where it already is changes nothing.
    scene.place(1, Rectangle{32, 0, 16, 16}, Rectangle{32, 0, 16, 16});
    check("a window placed where it is", !scene.dirty());
  }

  // The cursor is drawn over everything, and moving it damages what it left as well as what it
  // took. Nothing is saved underneath it: a composite is a redraw out of the window buffers, so
  // putting it back is drawing it again rather than restoring anything.
  {
    Picture screen(64, 32, kNothing);
    Picture red(64, 32, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();
    checkValue("no cursor before anything placed one", count(screen, 0x00000000), 0);

    scene.placeCursor(10, 4);
    check("placing it is a change", scene.dirty());
    auto shown = scene.composite();
    checkValue("one rectangle for it", shown.size(), 1);
    checkRectangle("where it is", shown[0], scene.cursor());
    // The arrow is a path, so its tip is a blended pixel rather than the outline exactly. What can
    // be checked is where the ink starts: the point given is covered and neither pixel outside it
    // is, which is what having the tip at that point means. Its left edge, which falls on whole
    // pixels, is the outline itself.
    check("the arrow starts at the point given", screen.at(10, 4) != kRed);
    checkValue("with nothing of it above that point", screen.at(10, 3), kRed);
    checkValue("or left of it", screen.at(9, 4), kRed);
    checkValue("and its outline down the left edge", screen.at(10, 9), 0x00000000);
    check("and there is white in it", count(screen, 0x00ffffff) > 0);
    check("and the window is still around it", screen.at(0, 0) == kRed);

    scene.placeCursor(30, 10);
    shown = scene.composite();
    checkValue("moving it damages two places", shown.size(), 2);
    checkValue("what it left is the window again", screen.at(10, 4), kRed);
    checkValue("and it is drawn where it went", screen.at(30, 15), 0x00000000);

    // A window redrawn under the arrow draws over it, so the arrow goes back inside that rectangle
    // rather than only when it moved.
    scene.damageWindow(1, Rectangle{28, 8, 8, 8});
    (void)scene.composite();
    checkValue("the arrow survives a redraw beneath it", screen.at(30, 15), 0x00000000);

    scene.hideCursor();
    shown = scene.composite();
    checkValue("hiding it damages where it was", shown.size(), 1);
    checkValue("and the window comes back", screen.at(30, 10), kRed);
  }

  // A decorated window is a frame with the client's buffer inside it. The chrome is the
  // compositor's and the content is the client's, and neither writes over the other.
  {
    Picture screen(200, 200, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());

    Rectangle frame{20, 20, 160, 160};
    auto content = scene.frame().content(frame);
    check("a frame this size has content in it", !content.empty());
    check("and the frame holds it", frame.holds(content));

    Picture red(content.width, content.height, kRed);
    scene.place(1, frame, content);
    scene.show(1, red.asBuffer(kUnitScale));
    (void)scene.composite();

    checkValue("the client's buffer fills the content and no more", count(screen, kRed),
               static_cast<size_t>(content.width) * content.height);
    checkValue("its top left corner", screen.at(content.x, content.y), kRed);
    check("the border is not the client's", screen.at(frame.x, frame.y) != kRed);
    check("and neither is the caption", screen.at(content.x, frame.y + 1) != kRed);
    checkValue("outside the frame is the desktop", screen.at(10, 10), kBackground);

    // The frame is what hides what is under it, not the content: a window uncovered by another's
    // caption has to be redrawn there too.
    checkValue("nothing of the screen under the frame shows through", count(screen, kNothing), 0);

    // Saying what the chrome looks like marks the caption and nothing else.
    desktop::compositor::Chrome chrome;
    chrome.title = "Console";
    chrome.active = true;
    scene.decorate(1, chrome);

    auto shown = scene.composite();
    checkValue("one rectangle for a caption", shown.size(), 1);
    checkRectangle("and it is the caption", shown[0], scene.frame().captionOf(frame));

    scene.decorate(1, chrome);
    check("saying the same thing twice", !scene.dirty());
  }

  // An undecorated window is one whose frame is its content, and nothing is drawn around it.
  {
    Picture screen(200, 200, kNothing);
    Picture red(160, 160, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{20, 20, 160, 160}, Rectangle{20, 20, 160, 160});
    scene.show(1, red.asBuffer(kUnitScale));

    desktop::compositor::Chrome chrome;
    chrome.title = "Console";
    scene.decorate(1, chrome);
    (void)scene.composite();

    checkValue("all of it is the client's", count(screen, kRed), 160u * 160);
  }

  // At a scale the arrow is bigger, because a cursor is a physical size the way a glyph is.
  {
    Picture screen(64, 32, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(240), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.placeCursor(0, 0);

    auto large = scene.cursor();
    Picture other(64, 32, kNothing);
    Scene single;
    single.attach(other.asOutput(kUnitScale), nullptr, windowIcons());
    single.setCursor(arrow());
    single.placeCursor(0, 0);

    check("2.0 draws a larger arrow than 1.0", large.width > single.cursor().width);
    checkValue("twice as wide", large.width, single.cursor().width * 2);
  }

  // Another cursor is placed by its own hotspot, and changing it damages both pictures' pixels.
  {
    Picture screen(100, 100, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.placeCursor(50, 50);
    (void)scene.composite();
    auto pointed = scene.cursor();
    checkValue("the arrow's tip is the pointer", pointed.x, 50u);

    scene.setCursor(desktop::compositor::testing::cursor(desktop::icons::cursors::kText));
    auto beam = scene.cursor();
    check("an I-beam is centred on the pointer",
          beam.x < 50 && beam.right() > 50 && beam.y < 50 && beam.bottom() > 50);
    check("changing the cursor damages", scene.dirty());
    auto shown = scene.composite();
    check("something is redrawn", !shown.empty());
    auto redrawn = shown.empty() ? Rectangle{} : shown[0];
    for (const auto &part : shown) {
      redrawn = redrawn.join(part);
    }
    check("both the old picture and the new one are redrawn",
          redrawn.join(pointed) == redrawn && redrawn.join(beam) == redrawn);

    scene.setCursor(std::nullopt);
    checkRectangle("no picture covers nothing", scene.cursor(), {});
  }

  // An overlay is drawn over a window made after it, which is what raise() is for: place() puts a
  // new window last, and last is what is drawn on top.
  {
    Picture screen(100, 100, kNothing);
    Picture red(100, 100, kRed);
    Picture green(100, 100, kGreen);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());

    // The overlay first, then a tiled window over the same pixels.
    scene.place(1, Rectangle{0, 0, 50, 50}, Rectangle{0, 0, 50, 50});
    scene.show(1, red.asBuffer(kUnitScale));
    scene.place(2, Rectangle{0, 0, 100, 100}, Rectangle{0, 0, 100, 100});
    scene.show(2, green.asBuffer(kUnitScale));
    (void)scene.composite();
    checkValue("without raising, the newer window covers it", count(screen, kRed), 0u);

    scene.raise(1);
    (void)scene.composite();
    checkValue("raised, the overlay is on top", count(screen, kRed), 50u * 50);
    checkValue("and the rest is still the window under it", count(screen, kGreen),
               100u * 100 - 50u * 50);

    // Raising what is already on top changes nothing and damages nothing.
    scene.raise(1);
    check("raising the top window is not a change", !scene.dirty());
  }

  if (failures) {
    printf("%d composition(s) were wrong.\n", failures);
    return 1;
  }

  printf("Compositing behaved.\n");
  return 0;
}
