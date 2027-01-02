/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compositing tests
 *   Desktop Core Program
 **********************************************************/
#include "ages.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "installed_icons_test.h"
#include "samples.h"
#include "scene.h"
#include "wallpaper.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <drawing/raster.h>
#include <drawing/tone.h>
#include <stdio.h>
#include <vector>

// Composition is arithmetic over memory, so no display is needed. The Scene composites into a
// raster canvas over an ordinary allocation and the pixels are read back.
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

struct Picture;

// A picture to compose into, at a scale.
struct Target {
  Picture *picture;
  uint32_t scale;
};

// A screen and a picture, both plain vectors, since a Scene only needs memory to write and read.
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

  Target asOutput(uint32_t scale) { return {this, scale}; }

  // Read in place, so changing the picture changes what the next composition draws, as a client
  // writing its shown buffer would.
  desktop::compositor::Buffer asBuffer(uint32_t scale) const {
    return {desktop::drawing::borrowRaster(
                {const_cast<uint32_t *>(pixels.data()), width, height, stride()}),
            scale};
  }

  // The same, as premultiplied pixels a translucent window blends over what is beneath it.
  desktop::compositor::Buffer asTranslucent(uint32_t scale) const {
    return {desktop::drawing::borrowRaster(
                {const_cast<uint32_t *>(pixels.data()), width, height, stride(), true}),
            scale,
            {},
            true};
  }

  void fill(const desktop::compositor::Rectangle &area, uint32_t color) {
    for (auto y = static_cast<uint32_t>(area.y); y < area.y + area.height; ++y) {
      for (auto x = static_cast<uint32_t>(area.x); x < area.x + area.width; ++x) {
        put(x, y, color);
      }
    }
  }
};

// A Scene that composes into the picture it was attached to, as the Compositor composes into its
// framebuffer.
class TestScene : public desktop::compositor::Scene {
public:
  void attach(const Target &target, desktop::drawing::Text *title = nullptr,
              const desktop::drawing::Icons *window = nullptr,
              const desktop::ui::Colors &colors = {}) {
    auto &picture = *target.picture;
    // In sRGB, as an output is unless its display is something else, so what is in another space
    // is converted.
    surface_ = desktop::drawing::wrapRaster(
        {picture.pixels.data(), picture.width, picture.height, picture.stride()},
        SkColorSpace::MakeSRGB());
    Scene::attach({picture.width, picture.height, target.scale}, title, window, colors);
  }

  std::vector<desktop::compositor::Rectangle> composite() {
    return Scene::composite(*surface_->getCanvas());
  }

  sk_sp<SkImage> snapshotWorkspace(const desktop::compositor::Rectangle &area) {
    return capture(area, [&](SkCanvas &canvas) { paintWorkspace(canvas, area); });
  }

  // As a GPU backend captures what a workspace's painting draws.
  template <typename Paint>
  sk_sp<SkImage> capture(const desktop::compositor::Rectangle &area, Paint paint) {
    auto info = SkImageInfo::Make(static_cast<int>(area.width), static_cast<int>(area.height),
                                  kBGRA_8888_SkColorType, kOpaque_SkAlphaType);
    auto surface = SkSurfaces::Raster(info);
    auto *canvas = surface->getCanvas();
    canvas->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
    paint(*canvas);
    return surface->makeImageSnapshot();
  }

private:
  sk_sp<SkSurface> surface_;
};

// The number of screen pixels holding a color, the cheapest way to check that something covered
// exactly what it should.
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

// Compare uncovered pixels with the Scene's default background.
constexpr uint32_t kBackground = desktop::ui::Colors{}.desktop;
constexpr uint32_t kRed = 0x00ff0000;
constexpr uint32_t kGreen = 0x0000ff00;
constexpr uint32_t kBlue = 0x000000ff;
constexpr uint32_t kNothing = 0x00777777;
// With nearest-pixel and with linear resampling: a window's damage redraws exactly what drawing the
// whole screen would, one changed buffer pixel at a time.
void scaledDamage() {
  for (auto smooth : {false, true})
    for (uint32_t scale : {120u, 150u, 180u, 240u}) {
      Picture incremental(97, 83, 0x00123456);
      Picture reference(97, 83, 0x00123456);
      Picture content(13, 9, 0x00765432);
      TestScene partial, complete;
      partial.attach(incremental.asOutput(scale), nullptr, windowIcons());
      partial.setCursor(arrow());
      partial.setSmoothResampling(smooth);
      complete.attach(reference.asOutput(scale), nullptr, windowIcons());
      complete.setCursor(arrow());
      complete.setSmoothResampling(smooth);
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
          partial.damageWindow(1, {static_cast<int32_t>(x), static_cast<int32_t>(y), 1, 1});
          complete.damage({0, 0, reference.width, reference.height});
          (void)partial.composite();
          (void)complete.composite();
          check(smooth ? "smoothly scaled partial damage matches full composition"
                       : "scaled partial damage matches full composition",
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

// Linear resampling blends neighboring buffer pixels, where nearest-pixel resampling copies one.
void smoothResampling() {
  using desktop::compositor::kUnitScale;
  Picture stripes(4, 1, kRed);
  stripes.put(1, 0, kBlue);
  stripes.put(3, 0, kBlue);
  for (auto smooth : {false, true}) {
    Picture screen(16, 4, kNothing);
    TestScene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setSmoothResampling(smooth);
    scene.place(1, {0, 0, 16, 4}, {0, 0, 16, 4});
    scene.show(1, stripes.asBuffer(kUnitScale / 4));
    (void)scene.composite();

    auto blended = false;
    for (uint32_t x = 0; x < screen.width; ++x) {
      auto pixel = screen.at(x, 1);
      blended |= (pixel != kRed) && (pixel != kBlue);
    }
    check(smooth ? "linear resampling blends neighbors" : "nearest resampling copies a pixel",
          blended == smooth);
  }
}

// A drop preview: a translucent fill in a rule of the selection color, over the windows, and gone
// again without a trace.
void dropHint() {
  using desktop::compositor::kUnitScale;
  constexpr uint32_t kSelection = 0x000a246a;

  Picture screen(40, 30, kNothing);
  Picture content(40, 30, kRed);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {0, 0, 40, 30}, {0, 0, 40, 30});
  scene.show(1, content.asBuffer(kUnitScale));
  (void)scene.composite();
  auto before = screen.pixels;

  scene.hint({10, 5, 20, 20}, 0);
  check("a hint damages its area", scene.dirty());
  (void)scene.composite();
  check("its edge is the selection color", screen.at(10, 5) == kSelection);
  check("two units deep", screen.at(11, 6) == kSelection && screen.at(12, 7) != kSelection);
  auto inside = screen.at(20, 15);
  check("inside, the window shows through it", inside != kRed && inside != kSelection);
  check("and nothing outside it changes", screen.at(5, 5) == kRed && screen.at(35, 28) == kRed);

  scene.hint({}, 0);
  (void)scene.composite();
  check("taking it away restores what was under it", screen.pixels == before);
}

// A window partly past the left and top of the screen is drawn from where it is, cropped to the
// screen, and its damage is held to the screen.
void partlyOffScreen() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  Picture screen(40, 30, kNothing);
  Picture content(30, 20, kRed);
  content.put(10, 5, kBlue);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {-10, -5, 30, 20}, {-10, -5, 30, 20});
  scene.show(1, content.asBuffer(kUnitScale));
  (void)scene.composite();
  checkValue("its buffer's pixel is drawn where it falls on the screen", screen.at(0, 0), kBlue);
  checkValue("and only the part on the screen is drawn", count(screen, kRed), 20u * 15 - 1);

  content.put(2, 2, kGreen);
  content.put(12, 8, kGreen);
  scene.damageWindow(1, {2, 2, 11, 7});
  auto shown = scene.composite();
  checkValue("damage partly past the edge is one change", shown.size(), 1);
  checkRectangle("held to the screen", shown[0], Rectangle{0, 0, 3, 4});
  checkValue("which shows the part on it", screen.at(2, 3), kGreen);
}

// A surface embedded in a window is drawn beneath the window's buffer, scaled to fill its area of
// the buffer, which moves and scales with the window, and shows where the window's pixels are
// transparent; its damage is mapped through both, and it goes when it is taken off, or once the
// window shows another buffer after it is unembedded.
void embeddedSurfaces() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  Picture screen(64, 32, kNothing);
  // Opaque red, but for a transparent hole where the surface goes.
  Picture window(32, 16, 0xffff0000);
  window.fill({4, 2, 8, 4}, 0);
  Picture film(4, 2, kGreen);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {8, 4, 32, 16}, {8, 4, 32, 16});
  scene.show(1, window.asTranslucent(kUnitScale));
  scene.embed(1, 2, {4, 2, 8, 4});
  (void)scene.composite();
  check("a surface without a buffer shows nothing", count(screen, kGreen) == 0);
  checkValue("what is beneath the window shows through it instead", count(screen, kBackground),
             64u * 32 - 32u * 16 + 8u * 4);

  scene.show(2, film.asBuffer(kUnitScale));
  scene.damageWindow(2, {0, 0, 4, 2});
  auto shown = scene.composite();
  checkValue("its first buffer is one change", shown.size(), 1);
  checkRectangle("where its area is in the window", shown[0], Rectangle{12, 6, 8, 4});
  checkValue("and it fills the area, scaled", count(screen, kGreen), 8u * 4);
  checkValue("beneath the window's buffer", count(screen, kRed), 32u * 16 - 8u * 4);

  film.put(3, 1, kBlue);
  scene.damageWindow(2, {3, 1, 1, 1});
  shown = scene.composite();
  checkValue("a pixel of it", shown.size(), 1);
  checkRectangle("is the screen pixels it was scaled to", shown[0], Rectangle{18, 8, 2, 2});
  checkValue("which show it", screen.at(19, 9), kBlue);

  // The window draws over it.
  window.put(4, 2, 0xff0000ff);
  scene.damageWindow(1, {4, 2, 1, 1});
  (void)scene.composite();
  checkValue("the window's opaque pixels hide it", screen.at(12, 6), kBlue);
  // The film's blue pixel is two by two of the screen's, and the window's one hides one more.
  checkValue("and only those", count(screen, kGreen), 8u * 4 - 4 - 1);
  window.put(4, 2, 0);
  scene.damageWindow(1, {4, 2, 1, 1});
  (void)scene.composite();

  // Its area is in the window's buffer pixels, so it scales with a resampled buffer.
  scene.place(1, {0, 0, 64, 32}, {0, 0, 64, 32});
  scene.show(1, window.asTranslucent(kUnitScale));
  (void)scene.composite();
  checkValue("a resampled window scales it too", count(screen, kGreen), 16u * 8 - 4 * 4);
  checkValue("the pixel that changed as well", count(screen, kBlue), 4u * 4);
  checkValue("where it now is", screen.at(23, 11), kBlue);

  scene.embed(1, 2, {});
  (void)scene.composite();
  check("taken off, it shows nothing", count(screen, kGreen) + count(screen, kBlue) == 0);
  scene.embed(1, 2, {0, 0, 2, 1});
  (void)scene.composite();
  check("placed where the window is opaque, the window hides it",
        count(screen, kGreen) + count(screen, kBlue) == 0);
  scene.embed(1, 2, {4, 2, 8, 4});
  (void)scene.composite();
  checkValue("placed again, it keeps its buffer", count(screen, kGreen) + count(screen, kBlue),
             16u * 8);

  scene.unembed(2);
  scene.damage({0, 0, 64, 32});
  (void)scene.composite();
  checkValue("unembedded, it shows until the window's next buffer",
             count(screen, kGreen) + count(screen, kBlue), 16u * 8);
  scene.damageWindow(2, {0, 0, 4, 2});
  check("but its damage is ignored", !scene.dirty());
  window.fill({4, 2, 8, 4}, 0xffff0000);
  scene.show(1, window.asTranslucent(kUnitScale));
  (void)scene.composite();
  checkValue("which shows in its place", count(screen, kRed), 64u * 32);

  // A window with a surface shown beneath it is not shown as it is.
  Picture whole(64, 32, kRed);
  scene.show(1, whole.asBuffer(kUnitScale));
  (void)scene.composite();
  check("a window alone makes up the screen", scene.sole() != nullptr);
  scene.embed(1, 3, {0, 0, 8, 8});
  scene.show(3, film.asBuffer(kUnitScale));
  check("but not with a surface beneath it", scene.sole() == nullptr);
}

// An opaque surface beneath a translucent window hides what is below the window, so damage within
// it starts drawing at that window: redrawing only a surface's damage, or a window's below it,
// gives the pixels drawing the whole screen does.
void embeddedOcclusion() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  Picture incremental(48, 32, kNothing);
  Picture reference(48, 32, kNothing);
  Picture below(48, 32, kRed);
  Picture window(24, 16, 0xffffffff);
  window.fill({4, 4, 16, 8}, 0);
  // Half transparent blue over the film's corner, as controls are drawn over it.
  window.fill({4, 8, 6, 4}, 0x80000080);
  Picture film(8, 4, kGreen);
  TestScene partial, complete;
  partial.attach(incremental.asOutput(kUnitScale));
  complete.attach(reference.asOutput(kUnitScale));
  for (auto *scene : {&partial, &complete}) {
    scene->place(1, {0, 0, 48, 32}, {0, 0, 48, 32});
    scene->show(1, below.asBuffer(kUnitScale));
    scene->place(2, {8, 8, 24, 16}, {8, 8, 24, 16});
    scene->show(2, window.asTranslucent(kUnitScale));
    scene->embed(2, 3, {4, 4, 16, 8});
    scene->show(3, film.asBuffer(kUnitScale));
    (void)scene->composite();
  }
  check("an opaque surface hides what is beneath its window",
        count(incremental, kRed) == 48u * 32 - 24u * 16);
  for (uint32_t step = 0; step < 4; ++step) {
    film.put(step, step % 4, 0x00102030 * (step + 1));
    partial.damageWindow(3, {static_cast<int32_t>(step), static_cast<int32_t>(step % 4), 1, 1});
    below.put(12 + step, 12, 0x00405060 + step);
    partial.damageWindow(1, {static_cast<int32_t>(12 + step), 12, 1, 1});
    complete.damage({0, 0, 48, 32});
    (void)partial.composite();
    (void)complete.composite();
    check("damage within a surface matches full composition",
          incremental.pixels == reference.pixels);
  }
}

// A translucent buffer opaque around its surfaces is blended only over the holes it leaves for
// them, and copied as opaque pixels elsewhere, so a window drawing that hides what is below it
// there and composition draws nothing below it; a hole whose surface shows nothing yet still shows
// what is below. Redrawing only what changed gives the pixels drawing the whole screen does.
void opaqueAroundSurfaces() {
  using desktop::compositor::kUnitScale;
  Picture incremental(48, 32, kNothing);
  Picture reference(48, 32, kNothing);
  Picture below(48, 32, kRed);
  Picture window(24, 16, 0xffffffff);
  window.fill({4, 4, 16, 8}, 0);
  // Half transparent blue, around the hole and in it.
  window.put(0, 0, 0x80000080);
  window.put(5, 5, 0x80000080);
  Picture film(8, 4, kGreen);
  TestScene partial, complete;
  partial.attach(incremental.asOutput(kUnitScale));
  complete.attach(reference.asOutput(kUnitScale));
  auto around = window.asTranslucent(kUnitScale);
  around.opaqueAround = true;
  for (auto *scene : {&partial, &complete}) {
    scene->place(1, {0, 0, 48, 32}, {0, 0, 48, 32});
    scene->show(1, below.asBuffer(kUnitScale));
    scene->place(2, {8, 8, 24, 16}, {8, 8, 24, 16});
    scene->show(2, around);
    scene->embed(2, 3, {4, 4, 16, 8});
    (void)scene->composite();
  }
  checkValue("around its holes, its pixels are drawn opaque", incremental.at(8, 8), 0x000080);
  checkValue("and a hole whose surface shows nothing shows what is below", incremental.at(20, 14),
             kRed);
  auto mixed = incremental.at(13, 13);
  check("its pixels blend over a hole", ((mixed >> 16) & 0xff) > 0x60 && (mixed & 0xff) > 0x60);
  for (auto *scene : {&partial, &complete}) {
    scene->show(3, film.asBuffer(kUnitScale));
    scene->damageWindow(3, {0, 0, 8, 4});
    (void)scene->composite();
  }
  checkValue("a surface fills its hole", incremental.at(20, 14), kGreen);
  mixed = incremental.at(13, 13);
  check("and the window's pixels blend over it",
        ((mixed >> 8) & 0xff) > 0x60 && (mixed & 0xff) > 0x60 && ((mixed >> 16) & 0xff) < 0x20);
  for (uint32_t step = 0; step < 4; ++step) {
    below.put(9 + step, 9, 0x00405060 + step);
    partial.damageWindow(1, {static_cast<int32_t>(9 + step), 9, 1, 1});
    below.put(20 + step, 14, 0x00405060 + step);
    partial.damageWindow(1, {static_cast<int32_t>(20 + step), 14, 1, 1});
    film.put(step, step % 4, 0x00102030 * (step + 1));
    partial.damageWindow(3, {static_cast<int32_t>(step), static_cast<int32_t>(step % 4), 1, 1});
    complete.damage({0, 0, 48, 32});
    (void)partial.composite();
    (void)complete.composite();
    check("damage around and within its holes matches full composition",
          incremental.pixels == reference.pixels);
  }

  // Without saying so, the same buffer blends everywhere.
  partial.show(2, window.asTranslucent(kUnitScale));
  partial.damage({0, 0, 48, 32});
  (void)partial.composite();
  mixed = incremental.at(8, 8);
  check("a buffer translucent everywhere blends around its holes too",
        ((mixed >> 16) & 0xff) > 0x60 && (mixed & 0xff) > 0x60);
}

// A window's buffer taken as its display's own space, as one drawing in it is, reads the client's
// pixels in place, so what the client draws into them later shows. SkImage::reinterpretColorSpace
// copies a raster image's pixels, and a lock screen on a display with its own primaries went on
// showing its buffers as they were when first composed.
void reinterpretedInPlace() {
  uint32_t pixels[4] = {0xffff0000, 0xffff0000, 0xffff0000, 0xffff0000};
  auto image = desktop::drawing::borrowRaster({pixels, 2, 2, 8});
  auto space = SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB, SkNamedGamut::kDisplayP3);
  auto described = desktop::drawing::reinterpretInPlace(image, space);
  check("a reinterpreted image is in its new space",
        described && SkColorSpace::Equals(described->colorSpace(), space.get()));
  pixels[0] = 0xff00ff00;
  uint32_t drawn[4] = {};
  auto surface = desktop::drawing::wrapRaster({drawn, 2, 2, 8}, space);
  surface->getCanvas()->drawImage(described, 0, 0);
  checkValue("and draws what its pixels hold now", drawn[0], 0xff00ff00);
  checkValue("as they were where unchanged", drawn[3], 0xffff0000);
}

// A buffer of video samples made into pixels for the CPU: two by two pixels of white, black, a
// saturated red and mid gray, in eight bits of BT.709's narrow range, the same in ten as P010 holds
// them, and in BT.601's full range, each pixel taking the chroma of the pair it is in.
void videoSamples() {
  using desktop::compositor::Samples;
  auto near = [](uint32_t got, uint32_t wanted) {
    for (int shift = 0; shift < 24; shift += 8) {
      auto a = static_cast<int>((got >> shift) & 0xff),
           b = static_cast<int>((wanted >> shift) & 0xff);
      if (std::abs(a - b) > 3) {
        return false;
      }
    }
    return (got >> 24) == 0xff;
  };
  // Four pixels a row, so each pair of columns has its own chroma: white and black share neutral
  // chroma, red and gray their own.
  // BT.709 narrow: white Y 235, black 16, gray 126; red (255, 0, 0) is Y 63, Cb 102, Cr 240.
  uint8_t luma8[] = {235, 16, 63, 126, 235, 16, 63, 126};
  uint8_t chroma8[] = {128, 128, 102, 240};
  uint32_t pixels[8] = {};
  desktop::compositor::convertSamples(Samples{1, false, false}, luma8, 4, chroma8, 4, 4, 2, pixels,
                                      16);
  check("eight-bit narrow BT.709 samples make white, black and gray",
        near(pixels[0], 0xffffffff) && near(pixels[1], 0xff000000) && near(pixels[4], 0xffffffff));
  // The pair of red and gray share the chroma red was made with, so the red is red.
  check("and red", near(pixels[2], 0xffff0000));

  // The same samples in ten bits, held in the highest of sixteen, little-endian.
  uint8_t luma16[16], chroma16[8];
  for (int i = 0; i < 8; ++i) {
    auto value = static_cast<uint16_t>((luma8[i] << 2) << 6);
    luma16[2 * i] = static_cast<uint8_t>(value & 0xff);
    luma16[2 * i + 1] = static_cast<uint8_t>(value >> 8);
  }
  for (int i = 0; i < 4; ++i) {
    auto value = static_cast<uint16_t>((chroma8[i] << 2) << 6);
    chroma16[2 * i] = static_cast<uint8_t>(value & 0xff);
    chroma16[2 * i + 1] = static_cast<uint8_t>(value >> 8);
  }
  uint32_t tenBits[8] = {};
  desktop::compositor::convertSamples(Samples{1, false, true}, luma16, 8, chroma16, 8, 4, 2,
                                      tenBits, 16);
  check("ten bits make the same pixels",
        near(tenBits[0], pixels[0]) && near(tenBits[1], pixels[1]) && near(tenBits[2], pixels[2]));

  // BT.601's full range: Y 255 is white and 0 black with neutral chroma.
  uint8_t fullLuma[] = {255, 0, 255, 0};
  uint8_t fullChroma[] = {128, 128, 128, 128};
  uint32_t full[4] = {};
  desktop::compositor::convertSamples(Samples{0, true, false}, fullLuma, 4, fullChroma, 4, 4, 1,
                                      full, 16);
  check("full-range BT.601 samples make white and black",
        near(full[0], 0xffffffff) && near(full[1], 0xff000000));

  // Every gray of either depth and range is the nearest color to it.
  auto nearest = [](bool fullRange, bool tenBits) {
    uint32_t count = tenBits ? 1024 : 256, scale = count / 256;
    auto store = [tenBits](std::vector<uint8_t> &into, uint32_t value) {
      if (tenBits) {
        into.push_back(static_cast<uint8_t>((value << 6) & 0xff));
        into.push_back(static_cast<uint8_t>(value >> 2));
      } else {
        into.push_back(static_cast<uint8_t>(value));
      }
    };
    std::vector<uint8_t> luma, chroma;
    for (uint32_t at = 0; at < count; ++at) {
      store(luma, at);
      store(chroma, count / 2);
    }
    std::vector<uint32_t> drawn(count);
    auto stride = static_cast<uint32_t>(luma.size());
    desktop::compositor::convertSamples(Samples{2, fullRange, tenBits}, luma.data(), stride,
                                        chroma.data(), stride, count, 1, drawn.data(), count * 4);
    for (uint32_t at = 0; at < count; ++at) {
      auto exact = fullRange ? at * 255.0 / (count - 1)
                             : std::clamp((at - 16.0 * scale) * 255 / (219 * scale), 0.0, 255.0);
      for (int shift = 0; shift < 24; shift += 8) {
        if (std::abs(((drawn[at] >> shift) & 0xff) - exact) > 0.52) {
          return false;
        }
      }
    }
    return true;
  };
  check("every gray of samples is the nearest color to it",
        nearest(false, false) && nearest(true, false) && nearest(false, true) &&
            nearest(true, true));
}

// A window brighter than the screen's white is drawn through its tone map, and so is a surface
// embedded in one, leaving the rest of the screen as it is.
void brightWindows() {
  using desktop::compositor::kUnitScale;
  auto space = SkColorSpace::MakeRGB(SkNamedTransferFn::kPQ, SkNamedGamut::kRec2020);
  // PQ's codes for 203 and 1000 cd/m², the reference white and the brightest.
  constexpr uint32_t kWhite = 0xff949494, kBright = 0xffc0c0c0;
  auto bright = [&](const Picture &picture, bool mapped) {
    auto buffer = picture.asBuffer(kUnitScale);
    buffer.image = desktop::drawing::reinterpretInPlace(buffer.image, space);
    if (mapped) {
      buffer.toneMap = desktop::drawing::toneMap(1000 / desktop::drawing::kReferenceWhite);
    }
    return buffer;
  };
  auto drawn = [&](bool mapped, bool embedded) {
    Picture screen(40, 30, kNothing);
    Picture plain(20, 30, kRed);
    Picture film(20, 30, kWhite);
    film.fill({0, 0, 10, 30}, kBright);
    TestScene scene;
    scene.attach(screen.asOutput(kUnitScale));
    scene.place(1, {0, 0, 20, 30}, {0, 0, 20, 30});
    scene.show(1, plain.asBuffer(kUnitScale));
    scene.place(2, {20, 0, 20, 30}, {20, 0, 20, 30});
    if (embedded) {
      Picture under(20, 30, 0);
      scene.show(2, under.asTranslucent(kUnitScale));
      scene.embed(2, 3, {0, 0, 20, 30});
      scene.show(3, bright(film, mapped));
      (void)scene.composite();
    } else {
      scene.show(2, bright(film, mapped));
      (void)scene.composite();
    }
    check("a window beside it is as it was", screen.at(10, 15) == kRed);
    return std::pair{screen.at(25, 15) & 0xff, screen.at(35, 15) & 0xff};
  };
  auto clipped = drawn(false, false);
  check("without a tone map all of it is white", clipped.first == 255 && clipped.second >= 253);
  for (auto embedded : {false, true}) {
    auto [brightest, white] = drawn(true, embedded);
    check("the brightest is white, and the reference white below it",
          brightest >= 253 && white > 210 && white < 240);
  }

  // On an output as bright as the window, only a still of it is drawn through a tone map.
  Picture screen(20, 30, kNothing);
  Picture film(20, 30, kWhite);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {0, 0, 20, 30}, {0, 0, 20, 30});
  auto buffer = bright(film, true);
  buffer.stillToneMap = std::exchange(buffer.toneMap, nullptr);
  scene.show(1, buffer);
  (void)scene.composite();
  check("its white is the screen's", (screen.at(5, 5) & 0xff) >= 253);
  uint32_t pixel = 0;
  auto info = SkImageInfo::Make(1, 1, kBGRA_8888_SkColorType, kPremul_SkAlphaType,
                                SkColorSpace::MakeSRGB());
  auto still = SkSurfaces::WrapPixels(info, &pixel, sizeof(pixel));
  scene.paintStill(*still->getCanvas(), {0, 0, 1, 1}, {{}, false});
  check("and darker in a still", (pixel & 0xff) > 210 && (pixel & 0xff) < 240);
  scene.damageWindow(1, {0, 0, 20, 30});
  (void)scene.composite();
  check("which leaves what is composed after it as it was", (screen.at(5, 5) & 0xff) >= 253);
}

// A translucent window's premultiplied pixels blend over what is beneath it, which it does not
// hide, and a change beneath it shows through when only the window below is damaged.
void translucentWindows() {
  using desktop::compositor::kUnitScale;
  using Surface = desktop::compositor::Scene::Surface;
  Picture screen(40, 30, kNothing);
  Picture below(40, 30, kRed);
  // Half-transparent blue, premultiplied: 0x80 alpha, blue at half strength.
  Picture glass(20, 10, 0x80000080);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {0, 0, 40, 30}, {0, 0, 40, 30});
  scene.show(1, below.asBuffer(kUnitScale));
  scene.place(2, {10, 10, 20, 10}, {10, 10, 20, 10}, Surface::kPopup);
  scene.show(2, {desktop::drawing::borrowRaster(
                     {glass.pixels.data(), glass.width, glass.height, glass.stride(), true}),
                 kUnitScale,
                 {},
                 true});
  (void)scene.composite();
  auto mixed = screen.at(15, 15);
  check("a translucent window blends with what is beneath",
        ((mixed >> 16) & 0xff) > 0x60 && ((mixed >> 16) & 0xff) < 0xa0 && (mixed & 0xff) > 0x60);
  check("and covers nothing outside itself", screen.at(5, 5) == kRed);

  // The window below changes; the translucent one above it is not committed again.
  std::fill(below.pixels.begin(), below.pixels.end(), kGreen);
  scene.damageWindow(1, {0, 0, 40, 30});
  (void)scene.composite();
  auto shown = screen.at(15, 15);
  check("a change beneath a translucent window shows through it",
        ((shown >> 8) & 0xff) > 0x60 && ((shown >> 16) & 0xff) < 0x20);
}

// Surfaces that ask for smoked glass see what is beneath them blurred and darkened, and see it
// again when it changes, over the whole of the surface and nowhere else.
void glassBackdrops() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr Rectangle everything{0, 0, 160, 120}, lower{40, 40, 80, 40}, upper{100, 60, 40, 40};
  Picture incremental(160, 120, kNothing), reference(160, 120, kNothing);
  Picture below(160, 120, 0x00ffffff);
  // Clear, so what is seen where they are is only what is beneath them.
  Picture first(80, 40, 0), second(40, 40, 0);
  TestScene partial, complete;
  partial.attach(incremental.asOutput(kUnitScale));
  complete.attach(reference.asOutput(kUnitScale));
  auto both = [&](auto action) {
    action(partial);
    action(complete);
  };
  auto compare = [&](const char *what) {
    complete.setEffects(false);
    complete.setEffects(true);
    auto drawn = partial.composite();
    (void)complete.composite();
    check(what, incremental.pixels == reference.pixels);
    return drawn;
  };
  auto brightness = [&](uint32_t x, uint32_t y) { return incremental.at(x, y) & 0xff; };
  both([&](TestScene &scene) {
    scene.setEffects(true);
    scene.place(1, everything, everything);
    scene.show(1, below.asBuffer(kUnitScale));
    scene.place(2, lower, lower, Surface::kPanel);
    scene.setBackdrop(2, 0x80000000);
    scene.show(2, first.asTranslucent(kUnitScale));
    scene.place(3, upper, upper, Surface::kPanel);
    scene.setBackdrop(3, 0x80000000);
    scene.show(3, second.asTranslucent(kUnitScale));
    scene.advance(1'000'000);
    scene.advance(1'200'000);
  });
  compare("glass is drawn the same in parts");
  check("what is behind glass is darker", brightness(60, 60) > 0x78 && brightness(60, 60) < 0x90);
  check("glass over glass is darker still", brightness(110, 70) < brightness(60, 60) - 0x10);
  check("beside it nothing changes", incremental.at(39, 60) == 0xffffff);

  // The surface's own drawing, and what is over it, leave the glass as it is.
  first.put(5, 5, 0xffff0000);
  both([](TestScene &scene) { scene.damageWindow(2, {5, 5, 1, 1}); });
  checkValue("a commit of its own redraws only what changed", compare("and draws the same").size(),
             1);
  check("where it changed", incremental.at(45, 45) == kRed);

  // Something beneath one of them does not disturb the other, but for what is over both.
  below.fill({44, 44, 8, 8}, 0xff000000);
  both([](TestScene &scene) { scene.damageWindow(1, {44, 44, 8, 8}); });
  auto before = brightness(60, 50);
  compare("a change beneath glass spreads over it");
  check("past where it changed", brightness(60, 50) < before);

  below.fill({0, 0, 160, 20}, 0xff000000);
  both([](TestScene &scene) { scene.damageWindow(1, {0, 0, 160, 20}); });
  auto drawn = compare("a change beside it does not reach it");
  check("nor redraw it", std::ranges::all_of(drawn, [&](const Rectangle &area) {
          return area.meet(lower).empty() && area.meet(upper).empty();
        }));

  // Moved, it sees what is behind its new place.
  both([](TestScene &scene) {
    scene.place(3, {0, 0, 40, 40}, {0, 0, 40, 40}, Surface::kPanel);
    scene.advance(2'000'000);
    scene.advance(2'200'000);
  });
  compare("moved glass sees what is behind it there");
  check("from the first", brightness(20, 5) < 0x60);

  both([](TestScene &scene) { scene.setBackdrop(3, std::nullopt); });
  compare("without glass");
  check("a clear surface shows what is beneath as it is", incremental.at(20, 30) == 0xffffff);

  // Without effects a plain color takes its place.
  partial.setEffects(false);
  (void)partial.composite();
  check("a plain color stands in for glass",
        brightness(80, 70) > 0x7c && brightness(80, 70) < 0x82);

  // A still of the surface alone has nothing behind it to see.
  partial.setEffects(true);
  auto surface =
      SkSurfaces::Raster(SkImageInfo::Make(80, 40, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
  surface->getCanvas()->translate(-40, -40);
  partial.paintStill(*surface->getCanvas(), lower, {{2}, true});
  SkBitmap still;
  still.allocPixels(surface->imageInfo());
  surface->readPixels(still, 0, 0);
  check("as it does in a picture of the surface alone", still.getColor(40, 30) == 0x80000000);
}

// An overlay given another size stays as it is until its client draws that size, so nothing is
// drawn where it grew meanwhile and it grows, shrinks and moves in one step, with and without a
// shadow.
void resizedOverlays() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr uint32_t kFace = desktop::ui::Colors{}.face;
  constexpr uint32_t kDark = 0xff202020;
  for (auto effects : {false, true}) {
    Picture screen(120, 100, kNothing);
    Picture below(120, 100, kRed);
    Picture small(40, 20, kDark), large(40, 50, kDark);
    TestScene scene;
    scene.attach(screen.asOutput(kUnitScale));
    scene.setEffects(effects);
    scene.place(1, {0, 0, 120, 100}, {0, 0, 120, 100});
    scene.show(1, below.asBuffer(kUnitScale));
    scene.place(2, {40, 25, 40, 20}, {40, 25, 40, 20}, Surface::kPopup);
    scene.show(2, small.asTranslucent(kUnitScale));
    scene.advance(1'000'000);
    scene.advance(2'000'000);
    (void)scene.composite();

    // What drawing the whole screen again gives, which damage alone must have left there.
    auto whole = [&] {
      auto drawn = screen.pixels;
      scene.damage({0, 0, 120, 100});
      (void)scene.composite();
      return drawn == screen.pixels;
    };
    auto before = screen.pixels;
    scene.place(2, {40, 25, 40, 50}, {40, 25, 40, 50}, Surface::kPopup);
    check("an overlay given a size its client has not drawn is drawn as it was", !scene.dirty());
    check("even when all of the screen is drawn", whole() && screen.pixels == before);

    scene.show(2, large.asTranslucent(kUnitScale));
    scene.damageWindow(2, {0, 0, 40, 50});
    (void)scene.composite();
    checkValue("and grows with the buffer for it", count(screen, kDark & 0xffffff), 40u * 50);
    check("leaving nothing stale", whole());

    before = screen.pixels;
    scene.place(2, {30, 30, 40, 20}, {30, 30, 40, 20}, Surface::kPopup);
    check("one that shrinks and moves waits too", !scene.dirty());
    scene.show(2, small.asTranslucent(kUnitScale));
    scene.damageWindow(2, {0, 0, 40, 20});
    (void)scene.composite();
    checkValue("and does both at once", count(screen, kDark & 0xffffff), 40u * 20);
    check("uncovering what was beneath it", whole() && screen.at(75, 70) == kRed);

    // A size it goes back to before its client draws another needs no buffer.
    scene.place(2, {30, 30, 40, 50}, {30, 30, 40, 50}, Surface::kPopup);
    scene.place(2, {50, 40, 40, 20}, {50, 40, 40, 20}, Surface::kPopup);
    (void)scene.composite();
    check("one given its old size back moves there",
          screen.at(89, 59) == (kDark & 0xffffff) && screen.at(31, 31) == kRed && whole());

    // Off the screen when its size changed, it has nothing to stay as; nor does a window that is
    // not an overlay wait. What is beneath a translucent one shows where its buffer does not reach.
    scene.place(2, {}, {});
    scene.place(2, {40, 25, 40, 50}, {40, 25, 40, 50}, Surface::kPopup);
    (void)scene.composite();
    check("a translucent overlay shown at another size has no face",
          screen.at(60, 30) == (kDark & 0xffffff) && screen.at(60, 60) == kRed &&
              count(screen, kFace) == 0);
    scene.place(3, {0, 0, 40, 20}, {0, 0, 40, 20});
    scene.show(3, small.asTranslucent(kUnitScale));
    scene.advance(3'000'000);
    scene.advance(4'000'000);
    scene.place(3, {0, 0, 40, 25}, {0, 0, 40, 25});
    (void)scene.composite();
    check("nor does a translucent tile", screen.at(5, 5) == (kDark & 0xffffff) &&
                                             screen.at(5, 22) == kRed && count(screen, kFace) == 0);
  }

  // A buffer at another scale than the output's keeps the size it was stretched to.
  Picture screen(64, 32, kNothing);
  Picture half(10, 5, kGreen);
  TestScene scene;
  scene.attach(screen.asOutput(2 * kUnitScale));
  scene.place(1, {0, 0, 20, 10}, {0, 0, 20, 10}, Surface::kPopup);
  scene.show(1, half.asBuffer(kUnitScale));
  scene.place(1, {0, 0, 40, 20}, {0, 0, 40, 20}, Surface::kPopup);
  (void)scene.composite();
  checkValue("a stretched overlay waits stretched", count(screen, kGreen), 20u * 10);
  scene.damageWindow(1, {0, 0, 10, 5});
  checkRectangle("and its damage is stretched as it is", scene.composite().at(0), {0, 0, 20, 10});
}

// Effect damage must produce the same pixels as drawing the entire screen, including shadows
// outside frames, blended window surfaces, and interrupted hints. A raster canvas exercises that
// scene contract on the build machine; enabling effects here does not select a live CPU backend.
void effectsDamage() {
  using Surface = desktop::compositor::Scene::Surface;
  for (uint32_t scale : {120u, 180u, 240u}) {
    Picture incremental(220, 180, kNothing), reference(220, 180, kNothing);
    Picture background(220, 180, kBlue), popup(65, 75, kRed), floating(60, 50, kGreen);
    TestScene partial, complete;
    partial.attach(incremental.asOutput(scale));
    complete.attach(reference.asOutput(scale));
    auto both = [&](auto action) {
      action(partial);
      action(complete);
    };
    auto compare = [&] {
      complete.damage({0, 0, reference.width, reference.height});
      (void)partial.composite();
      (void)complete.composite();
      check("effect damage matches full composition", incremental.pixels == reference.pixels);
    };
    both([&](TestScene &scene) {
      scene.setEffects(true);
      scene.place(1, {0, 0, 220, 180}, {0, 0, 220, 180});
      scene.show(1, background.asBuffer(scale));
      scene.place(2, {25, 25, 60, 50}, {25, 25, 60, 50}, Surface::kFloating);
      scene.show(2, floating.asBuffer(scale));
      scene.advance(800'000);
      scene.advance(920'000);
    });
    compare();
    check("a floating shadow reaches outside its frame", incremental.at(87, 60) != kBlue);
    check("a floating surface stays opaque", incremental.at(50, 50) == kGreen);
    floating.put(10, 10, kNothing);
    both([](TestScene &scene) { scene.damageWindow(2, {10, 10, 1, 1}); });
    compare();
    check("content-only damage redraws without changing the shadow",
          incremental.at(35, 35) == kNothing);

    both([&](TestScene &scene) {
      scene.place(3, {45, 10, 65, 75}, {45, 10, 65, 75}, Surface::kPopup);
      check("a popup waits for its buffer before animating", !scene.animating());
      scene.show(3, popup.asBuffer(scale));
      scene.advance(1'000'000);
    });
    compare();
    check("a transparent popup leaves the lower window visible", incremental.at(60, 40) == kGreen);
    check("a popup's first frame schedules animation", partial.animating());
    both([](TestScene &scene) { scene.advance(1'050'000); });
    compare();
    auto above = incremental.at(100, 12), below = incremental.at(100, 84);
    check("a popup fades across its whole surface",
          above == below && above != kRed && above != kBlue);

    // Moving a partially faded popup at a screen edge exercises clipped shadow damage.
    both([](TestScene &scene) {
      scene.place(3, {0, 0, 65, 75}, {0, 0, 65, 75}, Surface::kPopup);
      scene.advance(1'080'000);
    });
    compare();
    both([](TestScene &scene) { scene.forget(3, 1'080'000); });
    compare();
    check("closing during an entrance starts a fade out", partial.animating());
    both([](TestScene &scene) { scene.advance(1'140'000); });
    compare();
    both([](TestScene &scene) { scene.advance(1'200'000); });
    compare();
    check("a completed closing fade stops scheduling frames", !partial.animating());

    both([](TestScene &scene) {
      scene.place(2, {120, 115, 60, 50}, {120, 115, 60, 50}, Surface::kFloating);
    });
    compare();
    check("moving restores the old shadow", incremental.at(87, 60) == kBlue);
    both([](TestScene &scene) { scene.hint({20, 20, 75, 110}, 2'000'000); });
    both([](TestScene &scene) { scene.advance(2'000'000); });
    compare();
    both([](TestScene &scene) { scene.advance(2'060'000); });
    compare();
    both([](TestScene &scene) { scene.hint({110, 40, 100, 80}, 2'065'000); });
    both([](TestScene &scene) { scene.advance(2'065'000); });
    compare();
    both([](TestScene &scene) { scene.advance(2'110'000); });
    compare();
    both([](TestScene &scene) { scene.hint({10, 80, 85, 90}, 2'115'000); });
    both([](TestScene &scene) { scene.advance(2'115'000); });
    compare();
    both([](TestScene &scene) { scene.advance(2'240'000); });
    compare();
    check("a settled hint stops scheduling frames", !partial.animating());
    both([](TestScene &scene) { scene.hint({}, 2'250'000); });
    compare();
    check("a drop removes the hint immediately", !partial.animating());

    both([&](TestScene &scene) {
      scene.place(3, {45, 10, 65, 75}, {45, 10, 65, 75}, Surface::kPopup);
      scene.show(3, popup.asBuffer(scale));
      scene.advance(3'000'000);
      scene.hint({5, 5, 40, 40}, 3'000'000);
      scene.setEffects(false);
    });
    compare();
    check("CPU fallback cancels every transition", !partial.animating());
    check("CPU fallback shows the complete popup", incremental.at(60, 84) == kRed);
    check("CPU fallback removes the floating shadow", incremental.at(182, 150) == kBlue);
    both([](TestScene &scene) { scene.hint({}, 3'010'000); });
    compare();
    auto pixels = incremental.pixels;
    partial.advance(4'000'000);
    check("CPU effects perform no animation work", !partial.dirty());
    (void)partial.composite();
    check("idle scene pixels remain unchanged", incremental.pixels == pixels);

    both([&](TestScene &scene) {
      scene.setEffects(true);
      scene.forget(3, 4'000'000);
      scene.advance(4'120'000);
      scene.place(3, {45, 10, 65, 75}, {45, 10, 65, 75}, Surface::kPopup);
      scene.show(3, popup.asBuffer(scale));
      scene.advance(5'000'000);
      scene.advance(5'120'000);
    });
    compare();
    check("a completed fade stops scheduling frames", !partial.animating());
    check("a completed fade shows the whole popup", incremental.at(60, 84) == kRed);
    both([](TestScene &scene) {
      scene.place(2, {120, 115, 60, 50}, {120, 115, 60, 50}, Surface::kFlat);
    });
    compare();
    check("putting a surface in a tile removes its shadow", incremental.at(182, 150) == kBlue);

    // A floating drop target can follow every pointer report. Retarget several times between
    // frames, then check that the outline has traveled instead of restarting at the first target.
    both([](TestScene &scene) {
      scene.hint({10, 10, 40, 40}, 6'000'000);
      scene.advance(6'120'000);
    });
    compare();
    auto beforeMotion = incremental.pixels;
    for (uint64_t step = 1; step <= 8; ++step) {
      both([&](TestScene &scene) {
        scene.hint({static_cast<int32_t>(10 + step * 15), 10, 40, 40}, 6'120'000 + step * 4'000);
      });
      if (step % 4 == 0) {
        both([&](TestScene &scene) { scene.advance(6'120'000 + step * 4'000); });
        compare();
      }
    }
    check("a continuously retargeted hint moves", incremental.pixels != beforeMotion);
    check("the outline leaves its first target", incremental.at(10, 10) == kBlue);
    both([](TestScene &scene) { scene.hint({}, 6'155'000); });
    compare();
    check("canceling continuous motion stops animation", !partial.animating());
  }
}

// Focus and modal effects compose over opaque images, so their damage must still agree with a
// full redraw. Exercise interruption, nested parents, closed dialogs and CPU fallback without
// depending on fonts or a screenshot of an application.
void focusAndModalEffects() {
  using desktop::compositor::Chrome;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr uint32_t kSelection = 0x000a246a;
  for (uint32_t scale : {120u, 180u, 240u}) {
    Picture incremental(350, 290, kNothing), reference(350, 290, kNothing);
    Picture parent(220, 190, kGreen), dialog(145, 120, kRed), other(80, 180, kBlue);
    TestScene partial, complete;
    desktop::ui::Colors colors;
    colors.caption.inactiveStart = colors.caption.inactiveEnd = kRed;
    colors.caption.activeStart = colors.caption.activeEnd = kBlue;
    partial.attach(incremental.asOutput(scale), nullptr, nullptr, colors);
    complete.attach(reference.asOutput(scale), nullptr, nullptr, colors);
    auto both = [&](auto action) {
      action(partial);
      action(complete);
    };
    auto compare = [&] {
      complete.damage({0, 0, 350, 290});
      (void)partial.composite();
      (void)complete.composite();
      check("focus and modal damage matches full composition",
            incremental.pixels == reference.pixels);
    };
    Chrome chrome;
    both([&](TestScene &scene) {
      scene.setEffects(true);
      desktop::compositor::Rectangle frame{10, 10, 220, 190};
      scene.place(1, frame, scene.frame().content(frame));
      scene.decorate(1, chrome);
      scene.show(1, parent.asBuffer(scale));
      scene.place(3, {250, 20, 80, 180}, {250, 20, 80, 180});
      scene.show(3, other.asBuffer(scale));
      scene.advance(800'000);
      scene.advance(920'000);
    });
    compare();
    auto captionY = 10 + partial.frame().border() + 1;
    check("an inactive caption uses its endpoint", incremental.at(100, captionY) == kRed);
    chrome.active = true;
    both([&](TestScene &scene) {
      scene.decorate(1, chrome, 1'000'000);
      scene.advance(1'060'000);
    });
    compare();
    auto mixed = incremental.at(100, captionY);
    check("a focus transition blends between endpoints", mixed != kRed && mixed != kBlue);
    chrome.active = false;
    both([&](TestScene &scene) {
      scene.decorate(1, chrome, 1'060'000);
      scene.advance(1'060'000);
    });
    compare();
    check("reversing focus preserves its current color", incremental.at(100, captionY) == mixed);
    both([](TestScene &scene) { scene.advance(1'180'000); });
    compare();
    check("focus settles and stops scheduling frames", !partial.animating());

    both([&](TestScene &scene) {
      desktop::compositor::Rectangle frame{60, 50, 145, 120};
      scene.place(2, frame, scene.frame().content(frame), Surface::kDialog, 1);
      scene.decorate(2, Chrome{.active = true});
      scene.advance(2'000'000);
    });
    compare();
    check("a dialog without a buffer does not dim its parent", incremental.at(20, 100) == kGreen);
    both([&](TestScene &scene) {
      scene.show(2, dialog.asBuffer(scale));
      scene.advance(2'010'000);
    });
    compare();
    both([](TestScene &scene) { scene.advance(2'170'000); });
    compare();
    auto dimmed = incremental.at(20, 100);
    check("the blocked parent's content is faintly dimmed", dimmed != kGreen && dimmed != 0);
    check("other windows are not dimmed", incremental.at(280, 100) == kBlue);
    check("the dialog itself is not dimmed", incremental.at(100, 110) == kRed);

    both([](TestScene &scene) { scene.emphasize(2, 2'200'000); });
    compare();
    check("a blocked press highlights the dialog's frame", incremental.at(60, 50) == kSelection);
    check("emphasis leaves dialog content alone", incremental.at(100, 110) == kRed);
    both([](TestScene &scene) { scene.advance(2'460'000); });
    compare();
    check("dialog emphasis stops after its pulse", !partial.animating());

    both([&](TestScene &scene) {
      desktop::compositor::Rectangle frame{100, 105, 100, 90};
      scene.place(4, frame, scene.frame().content(frame), Surface::kDialog, 2);
      scene.advance(2'900'000);
    });
    compare();
    check("a pending nested dialog leaves the root dimmed", incremental.at(20, 100) == dimmed);
    check("a pending nested dialog leaves its parent undimmed", incremental.at(100, 110) == kRed);
    both([&](TestScene &scene) {
      scene.show(4, other.asBuffer(scale));
      scene.advance(3'000'000);
      scene.advance(3'160'000);
    });
    compare();
    check("nesting does not dim the root parent twice", incremental.at(20, 100) == dimmed);
    check("a dialog blocked by a nested dialog is dimmed", incremental.at(80, 110) != kRed);
    both([](TestScene &scene) {
      scene.forget(4, 3'200'000);
      scene.advance(3'200'000);
      scene.advance(3'360'000);
    });
    compare();
    check("closing the nested dialog restores its parent", incremental.at(100, 110) == kRed);
    both([](TestScene &scene) {
      scene.forget(2, 3'400'000);
      scene.advance(3'400'000);
      scene.advance(3'560'000);
    });
    compare();
    check("closing the last dialog restores the root parent", incremental.at(20, 100) == kGreen);
    auto beforeDrop = incremental.pixels;
    both([](TestScene &scene) { scene.confirmDrop({20, 20, 190, 140}, 4'000'000); });
    compare();
    check("a successful drop shows a destination outline", incremental.at(20, 20) == kSelection);
    check("confirmation does not fill the destination", incremental.at(30, 100) == kGreen);
    both([](TestScene &scene) { scene.advance(4'180'000); });
    compare();
    check("confirmation leaves no stale pixels", incremental.pixels == beforeDrop);
    check("confirmation stops scheduling frames", !partial.animating());

    both([&](TestScene &scene) {
      scene.decorate(1, Chrome{.active = true}, 5'000'000);
      desktop::compositor::Rectangle frame{60, 50, 145, 120};
      scene.place(2, frame, scene.frame().content(frame), Surface::kDialog, 1);
      scene.show(2, dialog.asBuffer(scale));
      scene.advance(5'010'000);
      scene.emphasize(2, 5'020'000);
      scene.confirmDrop({20, 20, 190, 140}, 5'020'000);
      scene.setEffects(false);
    });
    compare();
    check("CPU fallback cancels focus, modal and confirmation motion", !partial.animating());
    check("CPU fallback removes parent dimming", incremental.at(20, 100) == kGreen);
    check("CPU fallback shows the current focus immediately",
          incremental.at(100, captionY) == kBlue);
    check("CPU fallback shows the complete dialog", incremental.at(100, 110) == kRed);
    partial.confirmDrop({5, 5, 40, 40}, 6'000'000);
    partial.emphasize(2, 6'000'000);
    partial.advance(6'000'000);
    check("CPU emphasis and confirmation do no animation work",
          !partial.dirty() && !partial.animating());
  }
}

// Opening and closing share opacity across surface kinds. Retained resources must survive the
// client, while closed identifiers cannot be updated or raised and reused identifiers stay live.
void windowFades() {
  using desktop::compositor::Buffer;
  using desktop::compositor::Chrome;
  using desktop::compositor::kUnitScale;
  using Surface = desktop::compositor::Scene::Surface;
  for (auto surface : {Surface::kFlat, Surface::kFloating, Surface::kPopup, Surface::kDialog}) {
    Picture incremental(160, 130, kNothing), reference(160, 130, kNothing);
    Picture lower(160, 130, kBlue), replacement(60, 60, kGreen);
    auto owner = std::make_shared<Picture>(60, 60, kRed);
    std::weak_ptr<Picture> retained = owner;
    TestScene partial, complete;
    partial.attach(incremental.asOutput(kUnitScale));
    complete.attach(reference.asOutput(kUnitScale));
    auto both = [&](auto action) {
      action(partial);
      action(complete);
    };
    auto compare = [&] {
      complete.damage({0, 0, 160, 130});
      (void)partial.composite();
      (void)complete.composite();
      check("window fade damage matches full composition", incremental.pixels == reference.pixels);
    };
    both([&](TestScene &scene) {
      scene.place(1, {0, 0, 160, 130}, {0, 0, 160, 130});
      scene.show(1, lower.asBuffer(kUnitScale));
      scene.setEffects(true);
      desktop::compositor::Rectangle frame{40, 30, 60, 60};
      scene.place(2, frame, scene.frame().content(frame), surface);
      scene.decorate(2, Chrome{.active = true});
    });
    compare();
    check("a window without a buffer does not animate", !partial.animating());
    both([&](TestScene &scene) {
      auto buffer = owner->asBuffer(kUnitScale);
      buffer.keep = owner;
      scene.show(2, buffer);
      scene.advance(1'000'000);
    });
    compare();
    check("the first window frame starts transparent", incremental.at(60, 70) == kBlue);
    both([](TestScene &scene) { scene.advance(1'060'000); });
    compare();
    auto middle = incremental.at(60, 70);
    check("the window content blends with the lower window", middle != kRed && middle != kBlue);
    check("the window frame shares the fade", incremental.at(40, 30) != kBlue);
    owner->put(20, 20, kGreen);
    both([&](TestScene &scene) { scene.damageWindow(2, {20, 20, 1, 1}); });
    compare();
    both([](TestScene &scene) { scene.advance(1'120'000); });
    compare();
    check("opening settles at full opacity",
          incremental.at(60, 70) == kRed && !partial.animating());
    both([](TestScene &scene) { scene.forget(2, 1'120'000); });
    owner.reset();
    check("closing retains the backing resources", !retained.expired());
    checkValue("closing removes the live window immediately", partial.windows(), 1);
    both([&](TestScene &scene) {
      scene.show(2, replacement.asBuffer(kUnitScale));
      scene.place(2, {120, 100, 20, 20}, {120, 100, 20, 20}, Surface::kPanel);
      scene.show(2, replacement.asBuffer(kUnitScale));
      scene.raise(1);
      scene.raise(2);
    });
    compare();
    check("a reused identifier is an independent live window", incremental.at(125, 105) == kGreen);
    check("arranging live windows preserves a closing image", incremental.at(60, 70) == kRed);
    both([](TestScene &scene) { scene.advance(1'180'000); });
    compare();
    auto closing = incremental.at(60, 70);
    check("closing blends the last image with the lower window",
          closing != kRed && closing != kBlue);
    both([](TestScene &scene) { scene.advance(1'240'000); });
    compare();
    check("closing releases its backing resources", retained.expired());
    check("closing restores the underlying window", incremental.at(60, 70) == kBlue);
    check("completed fades stop scheduling frames", !partial.animating());
    checkValue("the reused identifier survives the closing fade", partial.windows(), 2);
    both([](TestScene &scene) { scene.forget(2, 1'240'000); });
    compare();
    check("the panel departs without a fade", !partial.animating());

    // CPU fallback and reattachment drop closing images rather than sampling their textures
    // with a new backend or replaying an entrance at a different output geometry.
    for (bool fallback : {false, true}) {
      owner = std::make_shared<Picture>(60, 60, kRed);
      retained = owner;
      both([&](TestScene &scene) {
        scene.place(2, {40, 30, 60, 60}, {40, 30, 60, 60}, surface);
        scene.show(2, Buffer{owner->asBuffer(kUnitScale).image, kUnitScale, owner});
        scene.advance(2'000'000);
        scene.advance(2'060'000);
      });
      compare();
      auto before = incremental.pixels;
      both([](TestScene &scene) { scene.forget(2, 2'060'000); });
      compare();
      check("closing during an entrance preserves current opacity", incremental.pixels == before);
      owner.reset();
      if (fallback) {
        both([](TestScene &scene) { scene.setEffects(false); });
      } else {
        partial.attach(incremental.asOutput(kUnitScale));
        complete.attach(reference.asOutput(kUnitScale));
      }
      compare();
      check("finishing transitions discards closing resources", retained.expired());
      check("finishing transitions leaves no closing animation", !partial.animating());
      check("finishing transitions restores pixels below closing images",
            incremental.at(60, 70) == kBlue);
    }
  }
}

// A tile placed with ease moves its frame from where it is drawn to where it was placed, drawing
// its buffer at its own size meanwhile, while other placements land at once.
void layoutMoves() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr uint32_t kFace = desktop::ui::Colors{}.face;
  Picture incremental(160, 60, kNothing), reference(160, 60, kNothing);
  Picture left(80, 60, kRed), right(80, 60, kGreen), whole(160, 60, kRed);
  TestScene partial, complete;
  partial.attach(incremental.asOutput(kUnitScale));
  complete.attach(reference.asOutput(kUnitScale));
  auto both = [&](auto action) {
    action(partial);
    action(complete);
  };
  auto compare = [&] {
    complete.damage({0, 0, 160, 60});
    (void)partial.composite();
    (void)complete.composite();
    check("layout move damage matches full composition", incremental.pixels == reference.pixels);
  };
  both([&](TestScene &scene) {
    scene.setEffects(true);
    // The left tile above the right one, so it covers the right one's closing image as it grows.
    scene.place(2, {80, 0, 80, 60}, {80, 0, 80, 60});
    scene.place(1, {0, 0, 80, 60}, {0, 0, 80, 60});
    scene.show(1, left.asBuffer(kUnitScale));
    scene.show(2, right.asBuffer(kUnitScale));
    scene.advance(1'000'000);
    scene.advance(1'200'000);
  });
  compare();

  // The right tile closes and the left one takes its place.
  both([&](TestScene &scene) {
    scene.forget(2, 2'000'000);
    scene.place(1, {0, 0, 160, 60}, {0, 0, 160, 60}, Surface::kFlat, 0, false, 2'000'000);
  });
  compare();
  check("an eased tile starts where it was drawn", incremental.at(120, 30) == kGreen);
  check("an eased tile animates", partial.animating());
  check("nothing is shown alone while a tile moves", partial.sole() == nullptr);
  both([](TestScene &scene) { scene.advance(2'060'000); });
  compare();
  // Halfway through the time an ease-out cubic has covered seven eighths of the way: 150 pixels.
  check("the buffer keeps its size as the frame grows", incremental.at(79, 30) == kRed);
  check("the face fills the frame beyond the buffer", incremental.at(149, 30) == kFace);
  check("the frame has not yet reached its place", incremental.at(150, 30) != kFace);
  both([&](TestScene &scene) {
    scene.show(1, whole.asBuffer(kUnitScale));
    scene.advance(2'090'000);
  });
  compare();
  check("a buffer for the new size is drawn as the frame moves", incremental.at(140, 30) == kRed);
  both([](TestScene &scene) { scene.advance(2'120'000); });
  compare();
  check("the tile lands where it was placed", count(incremental, kRed) == 160u * 60);
  check("a finished move stops animating", !partial.animating());

  // Retargeting starts from where it is drawn; a placement without ease lands at once.
  both([&](TestScene &scene) {
    scene.place(1, {0, 0, 80, 60}, {0, 0, 80, 60}, Surface::kFlat, 0, false, 3'000'000);
    scene.advance(3'060'000);
    scene.place(1, {0, 0, 40, 60}, {0, 0, 40, 60}, Surface::kFlat, 0, false, 3'060'000);
  });
  compare();
  check("a retargeted move continues from where it was drawn", incremental.at(80, 30) == kRed);
  both([](TestScene &scene) { scene.place(1, {0, 0, 120, 60}, {0, 0, 120, 60}); });
  compare();
  check("a placement without ease lands at once", incremental.at(100, 30) == kRed &&
                                                      incremental.at(130, 30) == kBackground &&
                                                      !partial.animating());

  // A floating window, and any window without effects, moves at once.
  both([&](TestScene &scene) {
    scene.place(1, {0, 0, 80, 60}, {0, 0, 80, 60}, Surface::kFloating, 0, false, 4'000'000);
  });
  check("a floating window does not ease", !partial.animating());
  both([&](TestScene &scene) {
    scene.place(1, {0, 0, 160, 60}, {0, 0, 160, 60}, Surface::kFlat, 0, false, 4'000'000);
  });
  check("a tile that was floating does not ease", !partial.animating());
  both([&](TestScene &scene) {
    scene.place(1, {0, 0, 80, 60}, {0, 0, 80, 60}, Surface::kFlat, 0, false, 5'000'000);
    scene.setEffects(false);
  });
  compare();
  check("turning effects off lands a moving tile",
        !partial.animating() && incremental.at(120, 30) == kBackground);
  both([&](TestScene &scene) {
    scene.place(1, {0, 0, 160, 60}, {0, 0, 160, 60}, Surface::kFlat, 0, false, 6'000'000);
  });
  compare();
  check("without effects a tile moves at once", incremental.at(120, 30) == kRed);

  // Chrome keeps its thickness around a moving decorated tile; compare() checks its damage.
  both([&](TestScene &scene) {
    scene.setEffects(true);
    Rectangle frame{0, 0, 80, 60};
    scene.place(1, frame, scene.frame().content(frame));
    scene.decorate(1, desktop::compositor::Chrome{.active = true});
    scene.show(1, left.asBuffer(kUnitScale));
    Rectangle wider{0, 0, 160, 60};
    scene.place(1, wider, scene.frame().content(wider), Surface::kFlat, 0, false, 7'000'000);
    scene.advance(7'030'000);
  });
  compare();
  both([](TestScene &scene) { scene.advance(7'120'000); });
  compare();
}

// Workspace motion preserves each surface's pixels, paints stationary UI separately, and retains
// an independent outgoing image. Compare incremental damage with full redraws through retargets.
void workspaceSlides() {
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr Rectangle area{0, 20, 200, 120};
  for (uint32_t scale : {120u, 180u, 240u}) {
    Picture incremental(200, 140, kNothing), reference(200, 140, kNothing);
    Picture red(200, 120, kRed), blue(200, 120, kBlue), green(200, 140, kGreen);
    TestScene partial, complete;
    partial.attach(incremental.asOutput(scale));
    complete.attach(reference.asOutput(scale));
    auto both = [&](auto action) {
      action(partial);
      action(complete);
    };
    auto compare = [&] {
      complete.damage({0, 0, 200, 140});
      (void)partial.composite();
      (void)complete.composite();
      check("workspace slide damage matches full composition",
            incremental.pixels == reference.pixels);
    };
    both([&](TestScene &scene) {
      scene.place(6, area, area);
      scene.show(6, blue.asBuffer(scale));
      scene.place(6, {}, {});
      scene.place(1, area, area);
      scene.show(1, red.asBuffer(scale));
      Rectangle frame{20, 35, 60, 80};
      scene.place(3, frame, scene.frame().content(frame), Surface::kFloating);
      scene.show(3, green.asBuffer(scale));
      scene.place(7, {85, 120, 40, 20}, {85, 120, 40, 20});
      scene.show(7, green.asBuffer(scale));
      scene.place(2, {0, 0, 200, 20}, {0, 0, 200, 20}, Surface::kPanel);
      scene.show(2, green.asBuffer(scale));
      scene.place(4, {140, 30, 45, 40}, {140, 30, 45, 40}, Surface::kPopup);
      scene.show(4, green.asBuffer(scale));
      scene.place(5, {95, 50, 35, 60}, {95, 50, 35, 60}, Surface::kDialog, 0, true);
      scene.show(5, green.asBuffer(scale));
      scene.setCursor(arrow());
      scene.placeCursor(5, 5);
      scene.setEffects(true);
      scene.forget(7, 1'000'000);
    });
    compare();
    auto before = incremental.pixels;
    both([&](TestScene &scene) {
      auto leaving = scene.snapshotWorkspace(area);
      scene.place(1, {}, {});
      scene.place(3, {}, {});
      scene.place(6, area, area);
      scene.slideWorkspace(std::move(leaving), area, true, 1'000'000);
    });
    // Hidden clients may replace and reuse their buffers without changing the outgoing picture.
    std::fill(red.pixels.begin(), red.pixels.end(), kNothing);
    compare();
    check("a workspace slide starts at the displayed picture", incremental.pixels == before);
    check("a workspace slide schedules frames", partial.animating());
    both([](TestScene &scene) { scene.advance(1'060'000); });
    compare();
    check("forward slides leave the old workspace on the left", incremental.at(10, 135) == kRed);
    check("forward slides bring the destination from the right", incremental.at(190, 135) == kBlue);
    check("closing windows remain in the outgoing view only", incremental.at(170, 135) == kBlue);
    check("the panel stays fixed", incremental.at(190, 5) == kGreen);
    check("the popup stays fixed", incremental.at(150, 40) == kGreen);
    check("a panel dialog stays fixed", incremental.at(110, 80) == kGreen);
    check("the cursor stays fixed", incremental.at(5, 5) == (before[5 * (200 + 7) + 5] & 0xffffff));

    blue.put(100, 100, kGreen);
    both([](TestScene &scene) {
      scene.damageWindow(6, {100, 100, 1, 1});
      scene.advance(1'060'000);
    });
    compare();
    check("the incoming workspace uses live buffer commits", incremental.at(159, 120) == kGreen);

    before = incremental.pixels;
    both([&](TestScene &scene) {
      // A reversal captures the current composition, including both moving planes, rather than
      // waiting for the original destination or jumping back to the original source picture.
      auto leaving = scene.snapshotWorkspace(area);
      scene.place(6, {}, {});
      scene.place(1, area, area);
      scene.slideWorkspace(std::move(leaving), area, false, 1'060'000);
    });
    compare();
    check("retargeting preserves the current picture", incremental.pixels == before);
    both([](TestScene &scene) { scene.advance(1'120'000); });
    compare();
    check("backward slides bring the destination from the left",
          incremental.at(10, 135) == kNothing);
    both([](TestScene &scene) { scene.advance(1'240'000); });
    compare();
    check("a retargeted slide settles after 180 ms", !partial.animating());
    check("a settled slide shows the live destination", incremental.at(190, 135) == kNothing);

    for (int finish = 0; finish < 3; ++finish) {
      both([&](TestScene &scene) {
        scene.setEffects(true);
        auto leaving = scene.snapshotWorkspace(area);
        scene.place(1, {}, {});
        scene.place(6, area, area);
        scene.slideWorkspace(std::move(leaving), area, true, 2'000'000);
        scene.advance(2'040'000);
      });
      compare();
      if (finish == 0) {
        both([](TestScene &scene) { scene.settleWorkspace(); });
      } else if (finish == 1) {
        both([](TestScene &scene) { scene.setEffects(false); });
      } else {
        partial.attach(incremental.asOutput(scale));
        complete.attach(reference.asOutput(scale));
      }
      compare();
      check("settling, CPU fallback and reattachment end workspace motion", !partial.animating());
      check("ending workspace motion shows the destination immediately",
            incremental.at(190, 135) == kBlue);
      both([&](TestScene &scene) {
        scene.place(6, {}, {});
        scene.place(1, area, area);
      });
      compare();
    }
    both([&](TestScene &scene) {
      scene.setEffects(false);
      auto leaving = scene.snapshotWorkspace(area);
      scene.place(1, {}, {});
      scene.place(6, area, area);
      scene.slideWorkspace(std::move(leaving), area, true, 3'000'000);
    });
    compare();
    check("CPU workspace switching is immediate",
          incremental.at(190, 135) == kBlue && !partial.animating());
    partial.advance(3'060'000);
    check("CPU workspace switching schedules no animation damage", !partial.dirty());
  }
}

// A swipe holds the workspace part of the way to the next, with a picture of it painted from its
// hidden windows, then lets it go or goes on to it without a jump.
void workspaceSwipes() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  constexpr Rectangle area{0, 20, 200, 120};
  Picture incremental(200, 140, kNothing), reference(200, 140, kNothing);
  Picture red(200, 120, kRed), blue(200, 120, kBlue), green(200, 140, kGreen);
  TestScene partial, complete;
  partial.attach(incremental.asOutput(kUnitScale));
  complete.attach(reference.asOutput(kUnitScale));
  auto both = [&](auto action) {
    action(partial);
    action(complete);
  };
  auto compare = [&] {
    complete.damage({0, 0, 200, 140});
    (void)partial.composite();
    (void)complete.composite();
    check("workspace swipe damage matches full composition",
          incremental.pixels == reference.pixels);
  };
  // Workspace A shows 1; B, hidden, has the tile 2 and over it the floating 3, both committed while
  // hidden, so never drawn.
  both([&](TestScene &scene) {
    scene.setEffects(true);
    scene.place(1, area, area);
    scene.show(1, red.asBuffer(kUnitScale));
    scene.place(4, {0, 0, 200, 20}, {0, 0, 200, 20}, Surface::kPanel);
    scene.show(4, green.asBuffer(kUnitScale));
    for (uint32_t window : {2u, 3u}) {
      scene.place(window, {}, {});
    }
    scene.show(2, blue.asBuffer(kUnitScale));
    scene.show(3, green.asBuffer(kUnitScale));
    scene.advance(1'000'000);
    scene.advance(1'200'000);
  });
  compare();
  auto resting = incremental.pixels;

  const TestScene::Unshown hidden[] = {{2, area, area, Surface::kFlat},
                                       {3, {20, 60, 30, 30}, {20, 60, 30, 30}, Surface::kFloating}};
  auto hold = [&](float position) {
    both([&](TestScene &scene) {
      scene.holdWorkspace(position, area);
      if (position > 0) {
        scene.setBeside(true, scene.capture(area, [&](SkCanvas &canvas) {
          scene.paintHidden(canvas, area, hidden);
        }));
      }
    });
  };
  hold(0.25f);
  compare();
  check("a held workspace follows the fingers",
        incremental.at(149, 135) == kRed && incremental.at(150, 135) == kBlue);
  check("the next is pictured from its hidden windows", incremental.at(175, 70) == kGreen);
  check("the panel stays", incremental.at(100, 10) == kGreen);
  check("holding still schedules no frames", !partial.animating() && !partial.dirty());
  check("and nothing is shown as it is", partial.sole() == nullptr);

  // What the workspace's windows draw meanwhile is seen where they are.
  red.put(100, 100, kBlue);
  both([](TestScene &scene) { scene.damageWindow(1, {100, 100, 1, 1}); });
  compare();
  check("a held workspace's windows go on drawing", incremental.at(50, 120) == kBlue);
  red.put(100, 100, kRed);

  // Pulled the other way there is nothing beside it.
  hold(-0.05f);
  compare();
  check("past the last there is no workspace",
        incremental.at(5, 135) != kBlue && incremental.at(5, 135) != kRed);
  check("and the workspace goes on from there", incremental.at(10, 135) == kRed);

  // Let go, it returns.
  hold(0.25f);
  both([](TestScene &scene) { scene.releaseWorkspace(2'000'000, 200'000); });
  compare();
  check("letting go moves nothing at once", incremental.at(150, 135) == kBlue);
  both([](TestScene &scene) { scene.advance(2'100'000); });
  compare();
  check("then it eases back", incremental.at(150, 135) == kRed && partial.animating());
  both([](TestScene &scene) { scene.advance(2'200'000); });
  compare();
  check("to its place",
        !partial.animating() && !partial.sliding() && incremental.pixels == resting);

  // Gone on with, the next is placed and shown from where the fingers left it, without fading in.
  hold(0.6f);
  compare();
  auto held = incremental.pixels;
  both([&](TestScene &scene) {
    auto leaving =
        scene.capture(area, [&](SkCanvas &canvas) { scene.paintWorkspace(canvas, area, true); });
    scene.place(1, {}, {});
    scene.place(2, area, area);
    scene.place(3, {20, 60, 30, 30}, {20, 60, 30, 30}, Surface::kFloating);
    scene.slideWorkspace(std::move(leaving), area, true, 3'000'000, 0.6f, 150'000);
    scene.advance(3'000'000);
  });
  compare();
  check("going on from a swipe changes nothing at once", incremental.pixels == held);
  both([](TestScene &scene) { scene.advance(3'150'000); });
  compare();
  check("and ends at the next workspace",
        !partial.sliding() && incremental.at(5, 135) == kBlue && incremental.at(199, 135) == kBlue);

  both([](TestScene &scene) { scene.setEffects(false); });
  hold(0.5f);
  compare();
  check("without effects nothing is held", !partial.sliding() && incremental.at(5, 135) == kBlue);
}

// Each placement puts the picture where the setting says, over the desktop color, at the output's
// size.
void wallpaperPlacements() {
  using desktop::compositor::composeWallpaper;
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Output;
  using Placement = desktop::ui::Wallpaper::Placement;
  constexpr uint32_t kColor = 0x00123456;
  Picture red(2, 2, kRed);
  auto picture = red.asBuffer(kUnitScale).image;

  auto composed = [&](const sk_sp<SkImage> &from, Output output, Placement placement) {
    Picture screen(output.width, output.height, kNothing);
    auto image = composeWallpaper(from, output, placement, kColor);
    check("a wallpaper is composed", image != nullptr);
    if (image) {
      check("at the output's size", image->width() == static_cast<int>(output.width) &&
                                        image->height() == static_cast<int>(output.height));
      check("and opaque", image->isOpaque());
      check("and read back",
            image->readPixels(SkImageInfo::MakeN32Premul(static_cast<int>(screen.width),
                                                         static_cast<int>(screen.height)),
                              screen.pixels.data(), screen.stride(), 0, 0));
    }
    return screen;
  };

  auto fill = composed(picture, {8, 4, kUnitScale}, Placement::kFill);
  checkValue("fill covers the screen", count(fill, kRed), 32);
  auto stretch = composed(picture, {8, 4, kUnitScale}, Placement::kStretch);
  checkValue("stretch covers the screen", count(stretch, kRed), 32);
  auto fit = composed(picture, {8, 4, kUnitScale}, Placement::kFit);
  checkValue("fit shows the whole picture", count(fit, kRed), 16);
  check("in the middle, with the color beside it", fit.at(1, 0) == kColor && fit.at(2, 0) == kRed &&
                                                       fit.at(5, 3) == kRed &&
                                                       fit.at(6, 3) == kColor);
  auto center = composed(picture, {8, 4, kUnitScale}, Placement::kCenter);
  checkValue("center shows the picture at its own size", count(center, kRed), 4);
  check("in the middle", center.at(3, 1) == kRed && center.at(4, 2) == kRed);
  auto doubled = composed(picture, {8, 4, 2 * kUnitScale}, Placement::kCenter);
  checkValue("one picture pixel per logical unit", count(doubled, kRed), 16);
  check("still in the middle", doubled.at(2, 0) == kRed && doubled.at(5, 3) == kRed);

  Picture stripes(2, 1, kRed);
  stripes.put(1, 0, kBlue);
  auto tile = composed(stripes.asBuffer(kUnitScale).image, {8, 4, kUnitScale}, Placement::kTile);
  checkValue("tiles repeat the picture", count(tile, kRed), 16);
  check("from the top left", tile.at(0, 0) == kRed && tile.at(1, 0) == kBlue &&
                                 tile.at(6, 3) == kRed && tile.at(7, 3) == kBlue);

  // Buffers are opaque, so the transparent picture is made apart from them.
  uint32_t clear[4] = {};
  auto transparent =
      composed(SkImages::RasterFromPixmapCopy(SkPixmap(SkImageInfo::MakeN32Premul(2, 2), clear, 8)),
               {8, 4, kUnitScale}, Placement::kStretch);
  checkValue("a transparent picture shows the color", count(transparent, kColor), 32);
}

// The scene shows a wallpaper wherever no window covers, and on an output of another size, the
// desktop color past its edges.
void wallpaperBackground() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  Picture screen(64, 32, kNothing);
  Picture green(64, 32, kGreen);
  Picture red(16, 8, kRed);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.setWallpaper(green.asBuffer(kUnitScale).image);
  (void)scene.composite();
  checkValue("the wallpaper covers an empty screen", count(screen, kGreen), 64u * 32);

  scene.place(1, {8, 8, 16, 8}, {8, 8, 16, 8});
  scene.show(1, red.asBuffer(kUnitScale));
  (void)scene.composite();
  checkValue("a window covers it", count(screen, kRed), 16u * 8);
  checkValue("and it shows around the window", count(screen, kGreen), 64u * 32 - 16 * 8);

  scene.place(1, {30, 8, 16, 8}, {30, 8, 16, 8});
  (void)scene.composite();
  check("and where the window was", screen.at(8, 8) == kGreen && screen.at(30, 8) == kRed);

  Picture smaller(32, 16, kNothing);
  scene.attach(smaller.asOutput(kUnitScale));
  scene.forget(1);
  (void)scene.composite();
  checkValue("a smaller output shows what fits of it", count(smaller, kGreen), 32u * 16);

  Picture larger(80, 40, kNothing);
  scene.attach(larger.asOutput(kUnitScale));
  (void)scene.composite();
  checkValue("a larger output shows all of it", count(larger, kGreen), 64u * 32);
  checkValue("with the color past its edges", count(larger, kBackground), 80u * 40 - 64 * 32);

  scene.setWallpaper(nullptr);
  scene.attach(screen.asOutput(kUnitScale));
  (void)scene.composite();
  checkValue("no wallpaper shows the color", count(screen, kBackground), 64u * 32);
}

// A workspace slide moves the wallpaper with both workspaces, as it moves their windows.
void wallpaperSlides() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  constexpr Rectangle area{0, 0, 40, 10};
  Picture screen(40, 10, kNothing);
  Picture halves(40, 10, kRed);
  for (uint32_t y = 0; y < 10; ++y) {
    for (uint32_t x = 20; x < 40; ++x) {
      halves.put(x, y, kBlue);
    }
  }
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.setEffects(true);
  scene.setWallpaper(halves.asBuffer(kUnitScale).image);
  (void)scene.composite();
  scene.slideWorkspace(scene.snapshotWorkspace(area), area, true, 1'000'000);
  scene.advance(1'030'000);
  (void)scene.composite();
  // Partway, the leaving wallpaper's red half has started out on the left, and the arriving one's
  // red half has come in on the right where a fixed wallpaper would still be blue.
  check("the slide has started and not finished",
        screen.at(0, 5) == kRed && screen.at(20, 5) == kBlue);
  check("the arriving wallpaper moves in with its workspace", screen.at(39, 5) == kRed);
}

// The buffer that alone makes up the screen, which the GPU backend may show as it is: a window's
// covering the output pixel for pixel, opaque, without chrome and with nothing over it.
void soleBuffer() {
  using desktop::compositor::Buffer;
  using desktop::compositor::kUnitScale;
  Picture screen(32, 16, kNothing);
  Picture whole(32, 16, kRed);
  Picture part(16, 8, kBlue);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  check("an empty screen has no sole buffer", scene.sole() == nullptr);

  scene.place(1, {0, 0, 32, 16}, {0, 0, 32, 16});
  scene.show(1, whole.asBuffer(kUnitScale));
  uint32_t window = 0;
  const auto *buffer = scene.sole(&window);
  check("a window covering the output pixel for pixel is alone",
        buffer && (window == 1) && (buffer->width() == 32) && (buffer->height() == 16));

  scene.place(2, {4, 4, 16, 8}, {4, 4, 16, 8});
  scene.show(2, part.asBuffer(kUnitScale));
  check("a window over it is not", scene.sole() == nullptr);
  scene.forget(2);
  check("and it is alone again once that window goes", scene.sole() != nullptr);

  auto pointer = std::make_shared<TestScene::Picture>(
      TestScene::Picture{part.asBuffer(kUnitScale).image, 0, 0, kUnitScale});
  scene.setCursor(pointer);
  scene.placeCursor(8, 8);
  check("nor is it with the cursor drawn over it", scene.sole() == nullptr);
  scene.hideCursor();
  check("but is with the cursor hidden", scene.sole() != nullptr);

  scene.show(1, Buffer{whole.asBuffer(kUnitScale).image, kUnitScale, {}, true});
  check("a translucent buffer is not alone", scene.sole() == nullptr);
  scene.show(1, whole.asBuffer(kUnitScale));
  scene.place(1, {0, 0, 32, 16}, {2, 2, 28, 12});
  scene.show(1, whole.asBuffer(kUnitScale));
  check("nor is a window drawn in a frame", scene.sole() == nullptr);
  scene.place(1, {0, 0, 32, 16}, {0, 0, 32, 16});
  scene.show(1, part.asBuffer(kUnitScale));
  check("nor a buffer stretched over the output", scene.sole() == nullptr);
  scene.show(1, whole.asBuffer(kUnitScale));
  check("and a buffer the output's size is alone again", scene.sole() != nullptr);

  Picture below(32, 12, kRed);
  scene.blacken(4);
  check("nor is it over rows that are to be black", scene.sole() == nullptr);
  scene.place(1, {0, 4, 32, 12}, {0, 4, 32, 12});
  scene.show(1, below.asBuffer(kUnitScale));
  check("one that leaves them out is", scene.sole() != nullptr);
}

// The rows beside a camera, above a window that leaves them out.
void blackRows() {
  using desktop::compositor::kUnitScale;
  Picture screen(32, 16, kNothing);
  Picture below(32, 12, kRed);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {0, 4, 32, 12}, {0, 4, 32, 12});
  scene.show(1, below.asBuffer(kUnitScale));
  scene.composite();
  auto desktop = screen.at(5, 1);
  scene.blacken(4);
  scene.composite();
  check("the rows a window leaves out are black",
        (screen.at(5, 1) & 0xffffff) == 0 && (screen.at(31, 3) & 0xffffff) == 0);
  check("and the window is as it was", screen.at(5, 4) == kRed);
  scene.blacken(0);
  scene.composite();
  check("until they are the desktop's again", screen.at(5, 1) == desktop && desktop != 0);
}

// What a screenshot shows: everything but the windows it leaves out, or only the windows it is of,
// clear around them, and none of what is drawn over the windows.
void stills() {
  using desktop::compositor::kUnitScale;
  using desktop::compositor::Rectangle;
  using Surface = desktop::compositor::Scene::Surface;
  for (auto effects : {false, true}) {
    Picture screen(40, 30, kNothing);
    Picture under(20, 30, kRed);
    Picture over(10, 10, kGreen);
    Picture notice(8, 6, kBlue);
    TestScene scene;
    scene.attach(screen.asOutput(kUnitScale));
    scene.setEffects(effects);
    scene.place(1, {0, 0, 20, 30}, {0, 0, 20, 30});
    scene.show(1, under.asBuffer(kUnitScale));
    scene.place(2, {15, 10, 10, 10}, {15, 10, 10, 10}, Surface::kPopup);
    scene.show(2, over.asBuffer(kUnitScale));
    scene.place(3, {30, 2, 8, 6}, {30, 2, 8, 6}, Surface::kPopup);
    scene.show(3, notice.asBuffer(kUnitScale));
    scene.advance(1'000'000);
    scene.advance(2'000'000);
    (void)scene.composite();
    scene.setCursor(arrow());
    scene.placeCursor(5, 5);
    scene.highlight({0, 0, 10, 10});
    scene.select({2, 2, 6, 6});

    auto still = [&scene](const Rectangle &area, const TestScene::Still &still) {
      auto surface = SkSurfaces::Raster(
          SkImageInfo::Make(static_cast<int>(area.width), static_cast<int>(area.height),
                            kBGRA_8888_SkColorType, kPremul_SkAlphaType));
      surface->getCanvas()->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
      scene.paintStill(*surface->getCanvas(), area, still);
      SkBitmap read;
      read.allocPixels(surface->imageInfo());
      surface->readPixels(read, 0, 0);
      return read;
    };

    auto all = still({0, 0, 40, 30}, {{3}, false});
    check("a still has the windows, without the cursor, highlight or selection",
          all.getColor(5, 5) == (0xff000000 | kRed) && all.getColor(0, 0) == (0xff000000 | kRed) &&
              all.getColor(20, 15) == (0xff000000 | kGreen));
    check("and the desktop, opaque, where one was left out",
          all.getColor(33, 4) == (0xff000000 | kBackground));
    check("drawing one leaves the damage to composite", scene.dirty());

    auto part = still({18, 12, 4, 4}, {{}, false});
    check("a part of it is from its own corner", part.getColor(0, 0) == (0xff000000 | kGreen));

    checkRectangle("what some windows lie within", scene.extentOf({1, 2}), {0, 0, 25, 30});
    checkRectangle("and one that is not there", scene.extentOf({9}), {});
    auto only = still(scene.extentOf({1, 2}), {{1, 2}, true});
    check("a still of windows has them", only.getColor(5, 5) == (0xff000000 | kRed) &&
                                             only.getColor(22, 15) == (0xff000000 | kGreen));
    check("and is clear around them, with no shadow",
          only.getColor(22, 5) == SK_ColorTRANSPARENT &&
              only.getColor(22, 21) == SK_ColorTRANSPARENT);
  }
}

// The shade a selection is drawn over: all of the output but what is selected.
void selecting() {
  using desktop::compositor::kUnitScale;
  constexpr uint32_t kSelection = 0x000a246a;
  Picture screen(40, 30, kNothing);
  Picture content(40, 30, kRed);
  TestScene scene;
  scene.attach(screen.asOutput(kUnitScale));
  scene.place(1, {0, 0, 40, 30}, {0, 0, 40, 30});
  scene.show(1, content.asBuffer(kUnitScale));
  (void)scene.composite();
  auto before = screen.pixels;

  scene.select({});
  check("a window is not alone beneath a selection", scene.sole() == nullptr);
  (void)scene.composite();
  auto shaded = screen.at(3, 3);
  check("with nothing selected the output is shaded",
        shaded != kRed && count(screen, shaded) == size_t{40} * 30);

  scene.select({10, 8, 12, 9});
  (void)scene.composite();
  check("what is selected is as it was", count(screen, kRed) == size_t{12} * 9 &&
                                             screen.at(10, 8) == kRed && screen.at(21, 16) == kRed);
  check("with a rule around it", screen.at(9, 7) == kSelection && screen.at(8, 6) == kSelection &&
                                     screen.at(23, 18) == kSelection);
  check("and shade beyond", screen.at(7, 5) == shaded && screen.at(24, 19) == shaded);

  scene.select({12, 10, 3, 3});
  (void)scene.composite();
  check("a smaller one shades what it gave up, once",
        count(screen, kRed) == 9 && screen.at(20, 15) == shaded && screen.at(8, 6) == shaded);

  scene.stopSelecting();
  (void)scene.composite();
  check("and nothing is left once it ends", screen.pixels == before);
}

int main() {
  soleBuffer();
  blackRows();
  stills();
  selecting();
  wallpaperPlacements();
  wallpaperBackground();
  wallpaperSlides();
  scaledDamage();
  smoothResampling();
  dropHint();
  partlyOffScreen();
  translucentWindows();
  resizedOverlays();
  embeddedSurfaces();
  embeddedOcclusion();
  opaqueAroundSurfaces();
  reinterpretedInPlace();
  videoSamples();
  brightWindows();
  effectsDamage();
  focusAndModalEffects();
  windowFades();
  layoutMoves();
  workspaceSlides();
  workspaceSwipes();
  glassBackdrops();
  using desktop::compositor::Buffer;
  using desktop::compositor::kUnitScale;
  using desktop::compositor::logicalFor;
  using desktop::compositor::pixelsFor;
  using desktop::compositor::Rectangle;
  using Scene = TestScene;

  // Scale arithmetic, rounding up one way and down the other, so a logical size always fits the
  // pixels it came from and a window is never half a pixel short of its screen.
  checkValue("1.0 of 1280", pixelsFor(1280, 120), 1280);
  checkValue("2.0 of 1280", pixelsFor(1280, 240), 2560);
  checkValue("1.5 of 1280", pixelsFor(1280, 180), 1920);
  checkValue("1.25 of 1281", pixelsFor(1281, 150), 1602);
  checkValue("a scale that does not divide", pixelsFor(101, 125), 106);
  checkValue("2560 pixels at 2.0", logicalFor(2560, 240), 1280);
  checkValue("2561 pixels at 2.0", logicalFor(2561, 240), 1280);
  using desktop::compositor::logicalAt;
  using desktop::compositor::pixelsAt;
  check("a position rounds up as an extent does", pixelsAt(101, 125) == 106);
  check("and up past the left", pixelsAt(-101, 125) == -105);
  check("a position in pixels rounds down", logicalAt(105, 125) == 100);
  check("and down past the left", logicalAt(-105, 125) == -101);
  checkValue("1920 pixels at 1.5", logicalFor(1920, 180), 1280);
  checkValue("a scale of nothing", logicalFor(1920, 0), 0);
  // 2560 pixels at 1.75 is 1462.9 units: rounded down, its pixels stop one short of the edge, and
  // rounded up, they reach it.
  using desktop::compositor::logicalCovering;
  checkValue("2560 pixels at 1.75 rounded down", pixelsFor(logicalFor(2560, 210), 210), 2559);
  checkValue("2560 pixels at 1.75 covered", logicalCovering(2560, 210), 1463);
  checkValue("covering pixels that divide", logicalCovering(2560, 240), 1280);
  checkValue("covering at a scale of nothing", logicalCovering(1920, 0), 0);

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

  // Attaching damages the whole screen, since the framebuffer's existing contents are unknown.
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

  // One window filling the screen, as the terminal does.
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

  // A window smaller than the screen leaves the rest to the compositor, which owns any strip the
  // layout did not cover.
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

  // Two windows, the newer on top, and removing it. Uncovering redraws from the buffer the
  // compositor kept rather than asking the client.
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

    scene.forget(2, 3'400'000);
    check("losing a window is a change", scene.dirty());
    auto shown = scene.composite();
    checkValue("the rectangle it left", shown.size(), 1);
    checkRectangle("is where it was", shown[0], Rectangle{0, 0, 16, 16});
    checkValue("and the window under it comes back", count(screen, kRed), 64u * 32);
  }

  // A window without a buffer is not drawn and does not hide what is below. A window exists from
  // createWindow and is visible from its first commit.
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

  // Its frame is drawn once it has a buffer. The damage that placed the window was spent while
  // there was nothing to draw, so the first buffer marks the chrome; the commit itself only reports
  // which content pixels changed.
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

    // A later buffer does not: only the committed damage changes.
    scene.show(1, red.asBuffer(kUnitScale));
    check("a later buffer is not", !scene.dirty());
  }

  // A window whose content size changes keeps its buffer unscaled until the client commits one for
  // the new size: cropped if it shrank, filled with the face color if it grew.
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

  // Damage in a window's pixels reaches the screen where that window is.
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

    // Clipped to the screen rather than rejected, so a caller that rounded outward need not be
    // exact.
    scene.damageWindow(1, Rectangle{0, 0, 1000, 1000});
    shown = scene.composite();
    checkValue("damage past the edge is clipped", shown.size(), 1);
    checkRectangle("to the screen", shown[0], Rectangle{8, 4, 56, 28});

    scene.damageWindow(99, Rectangle{0, 0, 4, 4});
    check("damage to a window nothing placed", !scene.dirty());
  }

  // A buffer shown for a different content size is scaled to fill it, which is how a client that
  // could not draw at the requested scale is shown until the correct frame arrives.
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

    // Damage in buffer pixels covers every screen pixel it touches, rounded outward.
    small.put(1, 1, kBlue);
    scene.damageWindow(1, Rectangle{1, 1, 1, 1});
    auto shown = scene.composite();
    checkValue("one rectangle", shown.size(), 1);
    checkRectangle("covering the quarter that pixel became", shown[0], Rectangle{32, 16, 32, 16});
    checkValue("and it was drawn", screen.at(63, 31), kBlue);
  }

  // Damage collapses rather than growing without bound, since over-copying is cheaper than an
  // unbounded list with a flush per entry.
  {
    Picture screen(256, 256, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    (void)scene.composite();

    for (int32_t index = 0; index < static_cast<int32_t>(Scene::kMaximumDamage); ++index) {
      scene.damage(Rectangle{index, index, 1, 1});
    }

    auto shown = scene.composite();
    checkValue("up to the cap they are kept apart", shown.size(), Scene::kMaximumDamage);

    for (int32_t index = 0; index <= static_cast<int32_t>(Scene::kMaximumDamage); ++index) {
      scene.damage(Rectangle{index * 2, index * 2, 1, 1});
    }

    shown = scene.composite();
    checkValue("past it they become one", shown.size(), 1);
    checkRectangle("holding them all", shown[0],
                   Rectangle{0, 0, static_cast<uint32_t>(Scene::kMaximumDamage) * 2 + 1,
                             static_cast<uint32_t>(Scene::kMaximumDamage) * 2 + 1});

    // A rectangle inside one already marked is not added.
    scene.damage(Rectangle{0, 0, 100, 100});
    scene.damage(Rectangle{10, 10, 10, 10});
    shown = scene.composite();
    checkValue("damage already covered", shown.size(), 1);

    // One that holds rectangles already marked replaces them.
    scene.damage(Rectangle{10, 10, 10, 10});
    scene.damage(Rectangle{40, 40, 10, 10});
    scene.damage(Rectangle{200, 200, 10, 10});
    scene.damage(Rectangle{0, 0, 100, 100});
    shown = scene.composite();
    checkValue("damage it now covers", shown.size(), 2);
    checkRectangle("the one outside it is kept", shown[0], Rectangle{200, 200, 10, 10});
    checkRectangle("beside the one holding the rest", shown[1], Rectangle{0, 0, 100, 100});

    // A rectangle entirely off screen is not damage.
    scene.damage(Rectangle{1000, 1000, 10, 10});
    check("damage off the screen", !scene.dirty());
  }

  // Moving a window damages both where it was and where it is.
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

  // The cursor is drawn over everything, and moving it damages both positions. Nothing is saved
  // beneath it: compositing redraws from window buffers, so restoring what was under it is just
  // drawing again.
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
    // The arrow is a path, so its tip is a blended pixel. The black's left edge falls on whole
    // pixels from the given point down, with a pixel of white outline left of it and the shadow
    // darkening the window beyond that. Nothing is drawn outside the damaged area.
    check("the arrow starts at the point given", screen.at(10, 4) != kRed);
    checkValue("its black runs down from there", screen.at(10, 9), 0x00000000);
    checkValue("inside a white outline", screen.at(9, 9), 0x00ffffff);
    auto shaded = screen.at(8, 9);
    check("with its shadow on the window beyond",
          shaded != kRed && (shaded & 0x00ffff) == 0 && (shaded >> 16) > 0);
    auto drawn = scene.cursor();
    auto outside = 0u;
    for (uint32_t y = 0; y < screen.height; ++y) {
      for (uint32_t x = 0; x < screen.width; ++x) {
        auto within = x >= drawn.x && x < drawn.right() && y >= drawn.y && y < drawn.bottom();
        outside += !within && screen.at(x, y) != kRed;
      }
    }
    checkValue("and nothing of it outside the area it damages", outside, 0u);

    scene.placeCursor(30, 10);
    shown = scene.composite();
    checkValue("moving it damages two places", shown.size(), 2);
    checkValue("what it left is the window again", screen.at(10, 4), kRed);
    checkValue("and it is drawn where it went", screen.at(30, 15), 0x00000000);

    // A window redrawn under the arrow draws over it, so the arrow is redrawn in that rectangle,
    // not only when it moves.
    scene.damageWindow(1, Rectangle{28, 8, 8, 8});
    (void)scene.composite();
    checkValue("the arrow survives a redraw beneath it", screen.at(30, 15), 0x00000000);

    scene.hideCursor();
    shown = scene.composite();
    checkValue("hiding it damages where it was", shown.size(), 1);
    checkValue("and the window comes back", screen.at(30, 10), kRed);
  }

  // A decorated window is a frame around the client's buffer. The chrome belongs to the compositor
  // and the content to the client, and neither overwrites the other.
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

    // The frame, not the content, hides what is below, so an area uncovered by another window's
    // caption is redrawn too.
    checkValue("nothing of the screen under the frame shows through", count(screen, kNothing), 0);

    // Setting the chrome state damages only the caption.
    desktop::compositor::Chrome chrome;
    chrome.title = "Terminal";
    chrome.active = true;
    scene.decorate(1, chrome);

    auto shown = scene.composite();
    checkValue("one rectangle for a caption", shown.size(), 1);
    checkRectangle("and it is the caption", shown[0], scene.frame().captionOf(frame));

    scene.decorate(1, chrome);
    check("saying the same thing twice", !scene.dirty());
  }

  // At any scale the chrome and content tile the frame, since the background is not filled under a
  // window: a pixel they missed would keep whatever the screen held before.
  for (uint32_t scale : {90u, 150u, 180u, 240u, 300u}) {
    Picture screen(400, 300, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(scale), nullptr, windowIcons());
    Rectangle frame{17, 23, 301, 233};
    auto content = scene.frame().content(frame);
    Picture red(content.width, content.height, kRed);
    scene.place(1, frame, content);
    scene.show(1, red.asBuffer(scale));
    desktop::compositor::Chrome chrome;
    chrome.title = "Terminal";
    scene.decorate(1, chrome);
    (void)scene.composite();

    char what[96];
    snprintf(what, sizeof(what), "at %u/120 nothing under the frame shows through", scale);
    checkValue(what, count(screen, kNothing), 0);
  }

  // Two swapchain images drawn in turn: each is drawn whole the first time, and afterwards with
  // what changed since it was last drawn, never the other's catch-up.
  {
    Picture screen(100, 100, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    desktop::compositor::ImageAges ages;
    int first = 0;
    int second = 0;
    auto pass = [&](const void *image) {
      ages.begin(image, scene);
      auto shown = scene.composite();
      ages.finish();
      return shown;
    };

    auto shown = pass(&first);
    checkValue("the first image is drawn whole", shown.size(), 1);
    checkRectangle("all of it", shown[0], Rectangle{0, 0, 100, 100});

    scene.damage(Rectangle{10, 10, 4, 4});
    shown = pass(&second);
    checkRectangle("so is the second", shown.at(0), Rectangle{0, 0, 100, 100});

    scene.damage(Rectangle{20, 20, 4, 4});
    shown = pass(&first);
    checkValue("the first then catches up on one change and draws its own", shown.size(), 2);

    scene.damage(Rectangle{30, 30, 4, 4});
    shown = pass(&second);
    checkValue("and the second does the same, without the first's catch-up", shown.size(), 2);
    checkRectangle("the change it missed", shown.at(0), Rectangle{30, 30, 4, 4});
    checkRectangle("its own", shown.at(1), Rectangle{20, 20, 4, 4});

    shown = pass(&first);
    checkValue("with nothing new, only what the image missed", shown.size(), 1);
    checkRectangle("which is the last change", shown.at(0), Rectangle{30, 30, 4, 4});

    shown = pass(&second);
    checkValue("and then nothing at all", shown.size(), 0);
  }

  // Switching fullscreen finishes closing images and desktop effects immediately.
  {
    Picture screen(100, 100, kNothing);
    Picture red(100, 100, kRed);
    Picture green(100, 100, kGreen);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale));
    scene.setEffects(true);
    scene.place(1, {0, 0, 100, 100}, {0, 0, 100, 100});
    scene.show(1, green.asBuffer(kUnitScale));
    scene.place(2, {20, 20, 60, 60}, {20, 20, 60, 60}, Scene::Surface::kPopup);
    scene.show(2, red.asBuffer(kUnitScale));
    scene.advance(0);
    scene.advance(200'000);
    scene.forget(2, 200'000);
    check("a closing image is animating", scene.animating());
    scene.settleEffects();
    (void)scene.composite();
    check("fullscreen has no residual desktop animation", !scene.animating());
    checkValue("the app occupies every pixel without a closing overlay", count(screen, kGreen),
               100u * 100);
  }

  // An undecorated window's frame is its content, with nothing drawn around it.
  {
    Picture screen(200, 200, kNothing);
    Picture red(160, 160, kRed);

    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.place(1, Rectangle{20, 20, 160, 160}, Rectangle{20, 20, 160, 160});
    scene.show(1, red.asBuffer(kUnitScale));

    desktop::compositor::Chrome chrome;
    chrome.title = "Terminal";
    scene.decorate(1, chrome);
    (void)scene.composite();

    checkValue("all of it is the client's", count(screen, kRed), 160u * 160);
  }

  // At a larger scale the arrow is bigger, since a cursor has a physical size like a glyph.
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

  // A client's picture is drawn at its hotspot, resampled from its scale to the output's, with
  // its transparent pixels showing the window; a null picture draws nothing.
  {
    Picture screen(64, 32, kNothing);
    Picture red(64, 32, kRed);
    Scene scene;
    scene.attach(screen.asOutput(240), nullptr, windowIcons());
    scene.place(1, Rectangle{0, 0, 64, 32}, Rectangle{0, 0, 64, 32});
    scene.show(1, red.asBuffer(240));
    // Four by four: opaque white but for a transparent top-left pixel, the hotspot at (1, 1).
    std::vector<uint32_t> pixels(16, 0xffffffff);
    pixels[0] = 0;
    auto image = SkImages::RasterFromData(
        SkImageInfo::Make(4, 4, kBGRA_8888_SkColorType, kPremul_SkAlphaType),
        SkData::MakeWithCopy(pixels.data(), pixels.size() * 4), 16);
    scene.setCursor(std::make_shared<const Scene::Picture>(Scene::Picture{image, 1, 1, 120}));
    scene.placeCursor(20, 10);
    (void)scene.composite();
    checkRectangle("a 1.0 picture covers twice its pixels at 2.0", scene.cursor(),
                   Rectangle{18, 8, 8, 8});
    checkValue("drawn from its hotspot", screen.at(20, 10), 0x00ffffff);
    checkValue("to its far corner", screen.at(25, 15), 0x00ffffff);
    checkValue("with its transparent pixel showing the window", screen.at(18, 8), kRed);
    checkValue("and nothing beyond it", screen.at(26, 16), kRed);

    scene.setCursor(std::shared_ptr<const Scene::Picture>());
    check("a null picture covers nothing", scene.cursor().empty());
    (void)scene.composite();
    checkValue("and what it covered is the window again", screen.at(20, 10), kRed);
  }

  // Another cursor is positioned by its own hotspot, and changing cursors damages both images'
  // pixels.
  {
    Picture screen(100, 100, kNothing);
    Scene scene;
    scene.attach(screen.asOutput(kUnitScale), nullptr, windowIcons());
    scene.setCursor(arrow());
    scene.placeCursor(50, 50);
    (void)scene.composite();
    auto pointed = scene.cursor();
    check("the arrow's tip is the pointer, its outline and shadow around it",
          pointed.x < 50 && pointed.y < 50 && pointed.right() > 60 && pointed.bottom() > 70);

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

  // An overlay is drawn over a window created after it, which is what raise() does: place() puts
  // new windows on top.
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

    // Raising the top window changes and damages nothing.
    scene.raise(1);
    check("raising the top window is not a change", !scene.dirty());

    // Nor does raising several that are already in that order.
    const std::array<uint32_t, 3> raised = {2, 9, 1};
    scene.raise(raised);
    check("nor is raising windows in the order they have", !scene.dirty());
    const std::array<uint32_t, 2> swapped = {1, 2};
    scene.raise(swapped);
    (void)scene.composite();
    checkValue("the last of those raised is on top", count(screen, kRed), 0u);
  }

  {
    // Drawn by the display, the cursor costs the scene nothing, and what it drew goes away.
    Picture screen(40, 40, kNothing);
    Picture bare(40, 40, kNothing);
    TestScene scene;
    TestScene withoutCursor;
    scene.attach(screen.asOutput(desktop::compositor::kUnitScale), nullptr, windowIcons());
    withoutCursor.attach(bare.asOutput(desktop::compositor::kUnitScale), nullptr, windowIcons());
    (void)withoutCursor.composite();
    scene.setCursor(arrow());
    scene.placeCursor(10, 10);
    (void)scene.composite();
    check("the Scene draws the cursor to begin with", screen.pixels != bare.pixels);

    scene.setCursorOnDisplay(true);
    check("moving it to the display damages what was drawn", scene.dirty());
    (void)scene.composite();
    check("and what was drawn goes away", screen.pixels == bare.pixels);

    scene.placeCursor(20, 20);
    check("moving the cursor on the display damages nothing", !scene.dirty());
    scene.setCursor(arrow());
    check("nor does changing its picture", !scene.dirty());

    auto image = scene.cursorImage(256, 48 * 1024);
    check("the cursor can be drawn alone", image.has_value());
    if (image) {
      check("with the pointer inside it",
            (image->hotspotX < image->width) && (image->hotspotY < image->height));
      check("and every pixel is in the image",
            image->pixels.size() == size_t{image->width} * image->height);
      auto opaque = std::count_if(image->pixels.begin(), image->pixels.end(),
                                  [](uint32_t pixel) { return (pixel >> 24) == 0xff; });
      check("its picture is in the image", opaque > 0);
    }
    check("an image over the limits is refused", !scene.cursorImage(4, 48 * 1024).has_value());

    // A picture's sRGB red, drawn for an output composing in Display P3, is less red there.
    auto red = SkImages::RasterFromBitmap([] {
      SkBitmap bitmap;
      bitmap.allocPixels(SkImageInfo::Make(4, 4, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
      bitmap.eraseColor(SK_ColorRED);
      bitmap.setImmutable();
      return bitmap;
    }());
    scene.setCursor(std::make_shared<const desktop::compositor::Scene::Picture>(
        desktop::compositor::Scene::Picture{red, 0, 0, desktop::compositor::kUnitScale}));
    auto standard = scene.cursorImage(256, 48 * 1024);
    auto wide = scene.cursorImage(
        256, 48 * 1024, SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB, SkNamedGamut::kDisplayP3));
    check("a cursor drawn with no space keeps sRGB's numbers",
          standard && !standard->pixels.empty() && (standard->pixels[0] == 0xffff0000));
    check("and one drawn for a wide output is converted into its space",
          wide && !wide->pixels.empty() && ((wide->pixels[0] >> 24) == 0xff) &&
              (((wide->pixels[0] >> 8) & 0xff) > 0x10) &&
              (((wide->pixels[0] >> 16) & 0xff) < 0xff));
    scene.setCursor(arrow());

    scene.setCursorOnDisplay(false);
    check("back on the Scene it is drawn again", scene.dirty());
    (void)scene.composite();
    check("at the pointer", screen.pixels != bare.pixels);
  }

  if (failures) {
    printf("%d composition(s) were wrong.\n", failures);
    return 1;
  }

  printf("Compositing behaved.\n");
  return 0;
}
