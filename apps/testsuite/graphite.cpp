#include <base/log.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <drawing/raster.h>
#include <drawing/tone.h>
#include <drawing/vulkan.h>
#include <gpu/native.h>
#include <string>
#include <tuple>
#include <unistd.h>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "../../services/compositor/ages.h"
#include "../../services/compositor/frame.h"
#include "../../services/compositor/scene.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "include/gpu/graphite/Image.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"
#include <algorithm>

namespace desktop {
namespace {
constexpr int kSize = 256;

// Pixels allowed to differ by more than kEdgeTolerance in some channel: anti-aliased edges are
// rasterized differently on the GPU, and nothing else should differ by that much.
constexpr int kEdgeTolerance = 16;
constexpr double kEdgeFraction = 0.01;

uint64_t microsecondsSince(const timespec &from) {
  timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec - from.tv_sec) * 1000000 +
         static_cast<uint64_t>((now.tv_nsec - from.tv_nsec) / 1000);
}

// Fills, compositor shadows and blended captions, an anti-aliased circle and stroke, a gradient
// and a translucent rotated rectangle exercise the UI's Graphite pipelines.
void drawScene(SkCanvas &canvas) {
  canvas.clear(SK_ColorWHITE);

  SkPaint shadow;
  shadow.setColor(SK_ColorBLACK);
  shadow.setImageFilter(SkImageFilters::DropShadowOnly(0, 3, 4, 4, 0x24000000, nullptr));
  canvas.drawRect(SkRect::MakeLTRB(10, 10, 100, 70), shadow);
  shadow.setImageFilter(SkImageFilters::DropShadowOnly(0, 1, 1, 1, 0x30000000, nullptr));
  canvas.drawRect(SkRect::MakeLTRB(10, 10, 100, 70), shadow);

  SkPaint solid;
  solid.setColor(SkColorSetRGB(0x20, 0x40, 0xc0));
  canvas.drawRect(SkRect::MakeLTRB(10, 10, 100, 70), solid);

  SkPaint round;
  round.setAntiAlias(true);
  round.setColor(SkColorSetRGB(0xd0, 0x30, 0x30));
  canvas.drawCircle(180, 50, 40, round);

  SkPoint ends[2] = {{10, 0}, {246, 0}};
  SkColor4f colors[2] = {SkColor4f::FromColor(SK_ColorBLACK),
                         SkColor4f::FromColor(SkColorSetRGB(0x00, 0xa0, 0x40))};
  SkPaint gradient;
  gradient.setShader(SkShaders::LinearGradient(
      ends, SkGradient(SkGradient::Colors(SkSpan(colors), SkTileMode::kClamp), {})));
  canvas.drawRect(SkRect::MakeLTRB(10, 110, 246, 160), gradient);

  SkPaint stroke;
  stroke.setAntiAlias(true);
  stroke.setStyle(SkPaint::kStroke_Style);
  stroke.setStrokeWidth(6);
  stroke.setColor(SkColorSetRGB(0x10, 0x10, 0x10));
  canvas.drawPath(SkPathBuilder().moveTo(20, 240).cubicTo(80, 170, 170, 250, 236, 180).detach(),
                  stroke);

  SkPaint translucent;
  translucent.setAntiAlias(true);
  translucent.setColor(SkColorSetARGB(0x80, 0x80, 0x20, 0xa0));
  canvas.save();
  canvas.rotate(30, 128, 128);
  canvas.drawRect(SkRect::MakeLTRB(80, 90, 176, 166), translucent);
  canvas.restore();

  // The endpoint images made on this canvas are blended during focus motion. Destroying the
  // frame's cache before submitting must leave both recorded images alive through completion.
  compositor::Frame frame(120);
  compositor::Rectangle bounds{110, 180, 130, 60};
  frame.paint(canvas, bounds, compositor::Chrome{.active = true}, bounds, 0.4f);
}

// Captured workspace images stay drawable after their surfaces and Scene have been destroyed,
// including a retarget that records a snapshot of another moving snapshot on the same recorder.
bool drawWorkspaceSlide(SkCanvas &canvas) {
  auto image = [&canvas](SkColor color) {
    auto surface = canvas.makeSurface(SkImageInfo::MakeN32Premul(kSize, kSize));
    if (!surface) {
      return sk_sp<SkImage>{};
    }
    surface->getCanvas()->clear(color);
    return surface->makeImageSnapshot();
  };
  compositor::Scene scene;
  scene.attach({kSize, kSize, 120});
  compositor::Rectangle area{0, 20, kSize, kSize - 20};
  scene.place(2, area, area);
  scene.show(2, {image(SK_ColorBLUE), 120});
  scene.place(2, {}, {});
  scene.place(1, area, area);
  scene.show(1, {image(SK_ColorRED), 120});
  scene.place(3, {0, 0, kSize, 20}, {0, 0, kSize, 20}, compositor::Scene::Surface::kPanel);
  scene.show(3, {image(SK_ColorGREEN), 120});
  scene.place(4, {170, 50, 30, 40}, {170, 50, 30, 40}, compositor::Scene::Surface::kFlat, 0, true);
  scene.show(4, {image(SK_ColorGREEN), 120});
  scene.setEffects(true);
  auto capture = [&] {
    auto surface = canvas.makeSurface(SkImageInfo::MakeN32Premul(area.width, area.height));
    if (!surface) {
      return sk_sp<SkImage>{};
    }
    auto *target = surface->getCanvas();
    target->translate(0, -20);
    scene.paintWorkspace(*target, area);
    return surface->makeImageSnapshot();
  };
  auto leaving = capture();
  if (!leaving) {
    return false;
  }
  scene.place(1, {}, {});
  scene.place(2, area, area);
  scene.slideWorkspace(std::move(leaving), area, true, 1'000'000);
  scene.advance(1'060'000);
  leaving = capture();
  if (!leaving) {
    return false;
  }
  scene.place(2, {}, {});
  scene.place(1, area, area);
  scene.slideWorkspace(std::move(leaving), area, false, 1'060'000);
  scene.advance(1'120'000);
  (void)scene.composite(canvas);
  return true;
}

// Fade a popup over patterned content while rotating through output images. Each reused image
// must restore the content beneath the popup before blending the next opacity over it.
int popupFade(drawing::VulkanContext &context, skgpu::graphite::Recorder &recorder) {
  auto info = SkImageInfo::Make(kSize, kSize, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  std::vector<uint32_t> cpu(kSize * kSize), gpu(kSize * kSize);
  auto raster = SkSurfaces::WrapPixels(info, cpu.data(), kSize * sizeof(uint32_t));
  sk_sp<SkSurface> outputs[3];
  for (auto &output : outputs) {
    output = SkSurfaces::RenderTarget(&recorder, info);
    if (!output) {
      return 1;
    }
  }
  auto prepare = [&](SkCanvas &canvas, compositor::Scene &scene) {
    auto lower = canvas.makeSurface(info);
    auto popup = canvas.makeSurface(info.makeWH(80, 90));
    if (!lower || !popup) {
      return false;
    }
    for (int y = 0; y < kSize; y += 8) {
      SkPaint paint;
      paint.setColor(y % 16 ? SK_ColorBLUE : SK_ColorGREEN);
      lower->getCanvas()->drawRect(SkRect::MakeXYWH(0, y, kSize, 8), paint);
    }
    popup->getCanvas()->clear(SK_ColorRED);
    scene.attach({kSize, kSize, 120});
    scene.place(1, {0, 0, kSize, kSize}, {0, 0, kSize, kSize});
    scene.show(1, {lower->makeImageSnapshot(), 120});
    scene.setEffects(true);
    scene.place(2, {70, 60, 80, 90}, {70, 60, 80, 90}, compositor::Scene::Surface::kPopup);
    scene.show(2, {popup->makeImageSnapshot(), 120});
    return true;
  };
  compositor::Scene reference, scene;
  if (!prepare(*raster->getCanvas(), reference) || !prepare(*outputs[0]->getCanvas(), scene)) {
    return 1;
  }
  compositor::ImageAges ages;
  auto pixels = SkPixmap(info, gpu.data(), kSize * sizeof(uint32_t));
  for (int step = 0; step <= 24; ++step) {
    auto now = 1'000'000 + step * 10'000;
    if (step == 12) {
      reference.forget(2, now);
      scene.forget(2, now);
    }
    reference.advance(now);
    scene.advance(now);
    reference.damage({0, 0, kSize, kSize});
    (void)reference.composite(*raster->getCanvas());
    auto &output = *outputs[step % 3];
    ages.begin(&output, scene);
    (void)scene.composite(*output.getCanvas());
    ages.finish();
    if (!context.readPixels(recorder, output, pixels)) {
      base::logError("Graphite: reading popup fade frame %d failed.", step);
      return 1;
    }
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        auto index = y * kSize + x;
        auto tolerance = x >= 70 && x < 150 && y >= 60 && y < 150 ? 2 : kEdgeTolerance;
        for (int shift = 0; shift < 32; shift += 8) {
          if (std::abs(static_cast<int>((cpu[index] >> shift) & 0xff) -
                       static_cast<int>((gpu[index] >> shift) & 0xff)) > tolerance) {
            base::logError("Graphite: popup fade frame %d at %d,%d is %08x; CPU is %08x.", step, x,
                           y, gpu[index], cpu[index]);
            return 1;
          }
        }
      }
    }
  }
  base::logInfo("Graphite: popup fades on reused output images match CPU drawing.");
  return 0;
}

// Smoked glass over patterned content, made on the GPU and on the CPU: its blur and the filter that
// darkens it, and its picture drawn again over another output image.
int glassBeneath(drawing::VulkanContext &context, skgpu::graphite::Recorder &recorder) {
  constexpr int kTolerance = 4;
  auto info = SkImageInfo::Make(kSize, kSize, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  std::vector<uint32_t> cpu(kSize * kSize), gpu(kSize * kSize);
  auto raster = SkSurfaces::WrapPixels(info, cpu.data(), kSize * sizeof(uint32_t));
  auto prepare = [&](SkCanvas &canvas, compositor::Scene &scene) {
    auto lower = canvas.makeSurface(info);
    auto clear = canvas.makeSurface(info.makeWH(120, 90));
    if (!lower || !clear) {
      return false;
    }
    lower->getCanvas()->clear(SK_ColorWHITE);
    SkPaint paint;
    for (int y = 0; y < kSize; y += 8) {
      paint.setColor(y < kSize / 2 ? SK_ColorBLACK : SK_ColorBLUE);
      lower->getCanvas()->drawRect(SkRect::MakeXYWH(kSize / 3, y, kSize, 4), paint);
    }
    clear->getCanvas()->clear(SK_ColorTRANSPARENT);
    scene.attach({kSize, kSize, 120});
    scene.place(1, {0, 0, kSize, kSize}, {0, 0, kSize, kSize});
    scene.show(1, {lower->makeImageSnapshot(), 120});
    scene.setEffects(true);
    scene.place(2, {30, 60, 120, 90}, {30, 60, 120, 90}, compositor::Scene::Surface::kPanel);
    scene.setBackdrop(2, 0);
    scene.show(2, {clear->makeImageSnapshot(), 120, {}, true});
    scene.advance(1'000'000);
    scene.advance(2'000'000);
    return true;
  };
  sk_sp<SkSurface> outputs[2];
  for (auto &output : outputs) {
    output = SkSurfaces::RenderTarget(&recorder, info);
    if (!output) {
      return 1;
    }
  }
  compositor::Scene reference, scene;
  if (!prepare(*raster->getCanvas(), reference) || !prepare(*outputs[0]->getCanvas(), scene)) {
    return 1;
  }
  (void)reference.composite(*raster->getCanvas());
  auto pixels = SkPixmap(info, gpu.data(), kSize * sizeof(uint32_t));
  for (auto &output : outputs) {
    timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    scene.damage(compositor::Rectangle{160, 0, 10, 10});
    if (&output != outputs) {
      scene.damageWindow(2, {0, 0, kSize, kSize});
      outputs[0]->draw(output->getCanvas(), 0, 0);
    }
    (void)scene.composite(*output->getCanvas());
    if (!context.readPixels(recorder, *output, pixels)) {
      base::logError("Graphite: reading smoked glass failed.");
      return 1;
    }
    base::logInfo("Graphite: smoked glass was drawn and read back in %llu us.",
                  static_cast<unsigned long long>(microsecondsSince(start)));
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        auto index = y * kSize + x;
        for (int shift = 0; shift < 32; shift += 8) {
          if (std::abs(static_cast<int>((cpu[index] >> shift) & 0xff) -
                       static_cast<int>((gpu[index] >> shift) & 0xff)) > kTolerance) {
            base::logError("Graphite: smoked glass at %d,%d is %08x; CPU is %08x.", x, y,
                           gpu[index], cpu[index]);
            return 1;
          }
        }
      }
    }
  }
  base::logInfo("Graphite: smoked glass matches CPU drawing.");
  return 0;
}

// Pictures in PQ and HLG, drawn by the scene through their tone map as an HDR window's buffer is:
// grays up the picture's height from black to the peak, less one component toward each side.
int toneMapped(drawing::VulkanContext &context, skgpu::graphite::Recorder &recorder) {
  // Where a color leaves the gamut a component crosses zero, where sRGB's curve is steepest and
  // rounding shows, so a few pixels there may differ by more.
  constexpr int kTolerance = 3;
  constexpr double kFraction = 0.001;
  auto info = SkImageInfo::Make(kSize, kSize, kBGRA_8888_SkColorType, kPremul_SkAlphaType,
                                SkColorSpace::MakeSRGB());
  std::vector<uint32_t> picture(kSize * kSize), cpu(kSize * kSize), gpu(kSize * kSize);
  // PQ's code for 1000 cd/m², and HLG's highest.
  for (auto [name, curve, peak] :
       {std::tuple{"PQ", drawing::pqCurve(), 192}, std::tuple{"HLG", drawing::hlgCurve(), 255}}) {
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        auto level = y * peak / (kSize - 1);
        auto lowered = level * std::abs(x - kSize / 2) / (kSize / 2);
        picture[static_cast<size_t>(y * kSize + x)] =
            0xff000000u | static_cast<uint32_t>((x < kSize / 2 ? level - lowered : level) << 16) |
            static_cast<uint32_t>(level << 8) |
            static_cast<uint32_t>(x < kSize / 2 ? level : level - lowered);
      }
    }
    auto image = drawing::reinterpretInPlace(
        drawing::borrowRaster({picture.data(), kSize, kSize, kSize * 4}),
        SkColorSpace::MakeRGB(curve, SkNamedGamut::kRec2020));
    auto texture = SkImages::TextureFromImage(&recorder, image.get(), {});
    auto raster = SkSurfaces::WrapPixels(info, cpu.data(), kSize * sizeof(uint32_t));
    auto target = SkSurfaces::RenderTarget(&recorder, info);
    if (!texture || !target) {
      base::logError("Graphite: no texture or target for a picture in %s.", name);
      return 1;
    }
    auto draw = [&, peak = drawing::kUsualPeak](SkCanvas &canvas, sk_sp<SkImage> shown) {
      compositor::Scene scene;
      scene.attach({kSize, kSize, 120});
      scene.place(1, {0, 0, kSize, kSize}, {0, 0, kSize, kSize});
      compositor::Buffer buffer{std::move(shown), 120};
      buffer.toneMap = drawing::toneMap(peak / drawing::kReferenceWhite);
      scene.show(1, std::move(buffer));
      (void)scene.composite(canvas);
    };
    draw(*raster->getCanvas(), image);
    draw(*target->getCanvas(), texture);
    if (!context.readPixels(recorder, *target, SkPixmap(info, gpu.data(), kSize * 4))) {
      base::logError("Graphite: reading a picture in %s failed.", name);
      return 1;
    }
    auto differing = 0;
    for (size_t index = 0; index < cpu.size(); ++index) {
      auto worst = 0;
      for (int shift = 0; shift < 32; shift += 8) {
        worst = std::max(worst, std::abs(static_cast<int>((cpu[index] >> shift) & 0xff) -
                                         static_cast<int>((gpu[index] >> shift) & 0xff)));
      }
      differing += worst > kTolerance;
    }
    auto white = gpu[(kSize - 1) * kSize + kSize / 2];
    if (differing > kSize * kSize * kFraction || (white & 0xff) < 250) {
      base::logError("Graphite: %d pixels of a picture in %s differ from CPU drawing, and its peak "
                     "is %08x.",
                     differing, name, white);
      return 1;
    }
    base::logInfo("Graphite: a picture in %s is tone mapped as CPU drawing is, but for %d pixels.",
                  name, differing);
  }
  return 0;
}
} // namespace

// Draws the same scene with the CPU and with Skia Graphite on Vulkan, and compares the pixels.
//
// On a machine with a Vulkan device, Venus with graphics=vulkan or an AMD GPU through RADV, the
// Graphite context must be made and must agree with the CPU drawing. Otherwise making one must fail
// cleanly. See library/drawing/README.md.
int testGraphite(bool accelerated) {
  timespec start;
  clock_gettime(CLOCK_MONOTONIC, &start);
  std::string why;
  auto context = drawing::VulkanContext::create(why);
  auto created = microsecondsSince(start);

  if (!context) {
    base::logInfo("Graphite: no Vulkan context: %s.", why.c_str());
    if (accelerated) {
      base::logError("Graphite: the machine has a Vulkan device, but no context was made.");
      return 1;
    }
    return 0;
  }

  if (!accelerated) {
    base::logError("Graphite: a Vulkan context was made on a machine without a Vulkan device.");
    return 1;
  }

  base::logInfo("Graphite: context on %s in %llu ms.", context->deviceName().c_str(),
                static_cast<unsigned long long>(created / 1000));

  auto info = SkImageInfo::Make(kSize, kSize, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  std::vector<uint32_t> cpu(kSize * kSize);
  std::vector<uint32_t> gpu(kSize * kSize, 0xdeadbeef);

  auto raster = SkSurfaces::WrapPixels(info, cpu.data(), kSize * sizeof(uint32_t));
  drawScene(*raster->getCanvas());

  auto recorder = context->graphite().makeRecorder();
  if (!recorder) {
    base::logError("Graphite: no recorder.");
    return 1;
  }

  auto failures = 0;

  // Compares what the GPU drew with the CPU drawing, and reports it with how long it took.
  auto compare = [&](const char *what, uint64_t drawn) {
    auto differing = 0;
    auto largest = 0;
    uint64_t total = 0;
    for (auto index = 0; index < kSize * kSize; ++index) {
      auto worst = 0;
      for (auto shift = 0; shift < 32; shift += 8) {
        auto difference = std::abs(static_cast<int>((cpu[index] >> shift) & 0xff) -
                                   static_cast<int>((gpu[index] >> shift) & 0xff));
        total += difference;
        worst = difference > worst ? difference : worst;
      }
      differing += worst > kEdgeTolerance;
      largest = worst > largest ? worst : largest;
    }

    base::logInfo("Graphite: %s in %llu us; %d of %d pixels differ by more than %d, the largest "
                  "by %d, mean %.3f per channel.",
                  what, static_cast<unsigned long long>(drawn), differing, kSize * kSize,
                  kEdgeTolerance, largest, static_cast<double>(total) / (kSize * kSize * 4));

    // Away from every edge, both must produce exactly the same color.
    auto inside = gpu[40 * kSize + 50] == cpu[40 * kSize + 50];
    if (!inside) {
      base::logError("Graphite: a solid fill is %08x on the GPU and %08x on the CPU.",
                     gpu[40 * kSize + 50], cpu[40 * kSize + 50]);
    }
    if (differing > kSize * kSize * kEdgeFraction) {
      base::logError("Graphite: too many pixels differ from the CPU drawing.");
    }
    failures += !inside || (differing > kSize * kSize * kEdgeFraction);
    // A missing image-filter pipeline must not silently turn off shadows on an otherwise valid
    // Vulkan context. This point is beneath the blue rectangle and outside every other shape.
    auto shadow = 72 * kSize + 50;
    auto shadowDifference =
        std::abs(static_cast<int>(gpu[shadow] & 0xff) - static_cast<int>(cpu[shadow] & 0xff));
    if (gpu[shadow] == SK_ColorWHITE || shadowDifference > kEdgeTolerance) {
      base::logError("Graphite: a compositor shadow is %08x on the GPU and %08x on the CPU.",
                     gpu[shadow], cpu[shadow]);
      ++failures;
    }
  };

  auto pixels = SkPixmap(info, gpu.data(), kSize * sizeof(uint32_t));

  // Twice, each waited for: the first frame includes compiling each pipeline, and the second is
  // what drawing costs once they are cached.
  const char *frames[] = {"frame 0 drawn and read back", "frame 1 drawn and read back"};
  for (auto *frame : frames) {
    clock_gettime(CLOCK_MONOTONIC, &start);
    auto surface = SkSurfaces::RenderTarget(recorder.get(), info);
    if (!surface) {
      base::logError("Graphite: no render target.");
      return 1;
    }

    drawScene(*surface->getCanvas());
    if (!context->readPixels(*recorder, *surface, pixels)) {
      base::logError("Graphite: reading the frame back failed.");
      return 1;
    }
    compare(frame, microsecondsSince(start));
  }

  // Damage clips through the shadow as well as its source rectangle. Filtering must draw the
  // same result in separate pieces as it does in one pass, without seams at clip boundaries.
  {
    clock_gettime(CLOCK_MONOTONIC, &start);
    auto clipped = SkSurfaces::RenderTarget(recorder.get(), info);
    if (!clipped) {
      return failures + 1;
    }
    auto &canvas = *clipped->getCanvas();
    for (int x = 0; x < kSize; x += 32) {
      SkAutoCanvasRestore restore(&canvas, true);
      canvas.clipRect(SkRect::MakeXYWH(x, 0, 32, kSize));
      drawScene(canvas);
    }
    if (!context->readPixels(*recorder, *clipped, pixels)) {
      return failures + 1;
    }
    compare("separate damage clips drawn and read back", microsecondsSince(start));
  }

  // Then a run of frames submitted without waiting, so each is queued while the GPU works on the
  // last, and one readback of the result.
  constexpr int kQueued = 20;
  clock_gettime(CLOCK_MONOTONIC, &start);
  auto surface = SkSurfaces::RenderTarget(recorder.get(), info);
  if (!surface) {
    base::logError("Graphite: no render target.");
    return 1;
  }

  for (auto frame = 0; frame < kQueued; ++frame) {
    drawScene(*surface->getCanvas());
    auto recording = recorder->snap();
    skgpu::graphite::InsertRecordingInfo inserted;
    inserted.fRecording = recording.get();
    if (!recording ||
        context->graphite().insertRecording(inserted) != skgpu::graphite::InsertStatus::kSuccess ||
        !context->graphite().submit()) {
      base::logError("Graphite: queuing frame %d failed.", frame);
      return failures + 1;
    }
  }

  std::fill(gpu.begin(), gpu.end(), 0xdeadbeef);
  if (!context->readPixels(*recorder, *surface, pixels)) {
    base::logError("Graphite: reading the queued frames back failed.");
    return failures + 1;
  }
  compare("20 frames queued without waiting, then read back,", microsecondsSince(start));

  // Read back without waiting: the pixels arrive in a later checkFinished(), once. A picture of
  // another size is refused, and nothing is called.
  {
    std::fill(gpu.begin(), gpu.end(), 0xdeadbeef);
    clock_gettime(CLOCK_MONOTONIC, &start);
    auto calls = 0;
    auto copied = false;
    auto read = [&](const SkPixmap *got) {
      ++calls;
      copied = got && got->readPixels(pixels);
    };
    if (context->startReadingPixels(*recorder, *surface, info.makeWH(kSize, kSize / 2), read) ||
        !context->startReadingPixels(*recorder, *surface, info, read)) {
      base::logError("Graphite: starting a readback was not refused and allowed as it should be.");
      return failures + 1;
    }
    auto started = microsecondsSince(start);
    while (!calls && microsecondsSince(start) < 5'000'000) {
      usleep(1000);
      context->checkFinished();
    }
    context->checkFinished();
    if (calls != 1 || !copied) {
      base::logError("Graphite: a readback not waited for was answered %d time(s).", calls);
      return failures + 1;
    }
    base::logInfo("Graphite: a readback was started in %llu us.",
                  static_cast<unsigned long long>(started));
    compare("a readback not waited for", microsecondsSince(start));
  }

  {
    auto slide = SkSurfaces::RenderTarget(recorder.get(), info);
    if (!slide || !drawWorkspaceSlide(*raster->getCanvas()) ||
        !drawWorkspaceSlide(*slide->getCanvas()) ||
        !context->readPixels(*recorder, *slide, pixels)) {
      base::logError("Graphite: capturing or reading workspace motion failed.");
      return failures + 1;
    }
    if (cpu != gpu) {
      base::logError(
          "Graphite: workspace snapshots and retargeted motion differ from CPU drawing.");
      ++failures;
    } else {
      base::logInfo("Graphite: workspace snapshots and retargeted motion match CPU drawing.");
    }
  }

  auto compositorContext = drawing::VulkanContext::create(
      why, drawing::VulkanContext::Use::kOffscreen, drawing::VulkanContext::Paths::kAtlas);
  auto compositorRecorder =
      compositorContext ? compositorContext->graphite().makeRecorder() : nullptr;
  if (!compositorRecorder) {
    base::logError("Graphite: no context or recorder for popup fades: %s.", why.c_str());
    return failures + 1;
  }
  return failures + popupFade(*compositorContext, *compositorRecorder) +
         glassBeneath(*compositorContext, *compositorRecorder) +
         toneMapped(*compositorContext, *compositorRecorder);
}

namespace {
// A full screen on the laptop.
constexpr int kSharedWidth = 1920;
constexpr int kSharedHeight = 1080;
constexpr int kTimedFrames = 60;

// Two patterns a client might write, different in every pixel.
uint32_t firstPattern(int x, int y) {
  return 0xff000000u | (static_cast<uint32_t>(x & 0xff) << 16) |
         (static_cast<uint32_t>(y & 0xff) << 8) | static_cast<uint32_t>((x ^ y) & 0xff);
}
uint32_t secondPattern(int x, int y) { return firstPattern(x, y) ^ 0x00ffffffu; }

// Draws `image` over the whole of `surface` `frames` times, unscaled and replacing what is there,
// as the compositor draws a window buffer, waiting for each. The GPU time in microseconds of each
// after the first; empty if a frame could not be timed.
std::vector<uint64_t> timeSampling(drawing::VulkanContext &context,
                                   skgpu::graphite::Recorder &recorder, SkSurface &surface,
                                   const sk_sp<SkImage> &image, int frames) {
  auto &graphite = context.graphite();
  std::vector<uint64_t> times;
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  for (int frame = 0; frame < frames; ++frame) {
    surface.getCanvas()->drawImage(image, 0, 0, SkSamplingOptions(SkFilterMode::kNearest), &paint);
    auto recording = recorder.snap();
    long long elapsed = -1;
    skgpu::graphite::InsertRecordingInfo info;
    info.fRecording = recording.get();
    info.fGpuStatsFlags = skgpu::GpuStatsFlags::kElapsedTime;
    info.fFinishedContext = &elapsed;
    info.fFinishedWithStatsProc = [](skgpu::graphite::GpuFinishedContext context,
                                     skgpu::CallbackResult result, const skgpu::GpuStats &stats) {
      if (result == skgpu::CallbackResult::kSuccess) {
        *static_cast<long long *>(context) = static_cast<long long>(stats.elapsedTime / 1000);
      }
    };
    if (!recording || graphite.insertRecording(info) != skgpu::graphite::InsertStatus::kSuccess) {
      return {};
    }
    graphite.submit(skgpu::graphite::SyncToCpu::kYes);
    if (elapsed < 0) {
      return {};
    }
    if (frame) {
      times.push_back(static_cast<uint64_t>(elapsed));
    }
  }
  std::sort(times.begin(), times.end());
  return times;
}
} // namespace

// A window buffer the GPU samples in place: an image made by drawing::VulkanContext, exported,
// opened again through libgpu as the compositor will, and written through the pageset libgpu gives,
// as a client will. Graphite must draw what was written, both before its first draw and after, and
// the time to draw it is compared with drawing the same pixels from an ordinary texture. See
// library/drawing/README.md, Shared images.
//
// Only an AMD, Intel or Apple GPU can share memory, so elsewhere this checks that the
// image is refused or never reached.
int testSharedImage() {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_XE_NATIVE);
  }
  if (!gpu) {
    gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_ASAHI_NATIVE);
  }
  std::string why;
  auto context = gpu ? drawing::VulkanContext::create(why) : nullptr;
  if (!context) {
    if (gpu) {
      base::logError("Shared image: no Vulkan context on the GPU: %s.", why.c_str());
      desktop_gpu_close(gpu);
      return 1;
    }
    base::logInfo("Shared image: no GPU shares memory.");
    return 0;
  }

  auto failures = 0;
  auto recorder = context->graphite().makeRecorder();
  auto shared =
      recorder ? context->makeSharedImage(*recorder, {kSharedWidth, kSharedHeight}, why) : nullptr;
  if (!shared) {
    base::logError("Shared image: none was made: %s.", recorder ? why.c_str() : "no recorder");
    desktop_gpu_close(gpu);
    return 1;
  }

  // What a compositor does with it: export, import through its own connection, and take the pages.
  auto descriptor = shared->exportMemory();
  auto *resource = descriptor >= 0 ? desktop_gpu_resource_import(gpu, descriptor) : nullptr;
  if (descriptor >= 0) {
    close(descriptor);
  }
  uint64_t handle = 0;
  uint64_t size = 0;
  uint32_t cache = 0;
  if (!resource || desktop_gpu_resource_pages(resource, &handle, &size, &cache)) {
    base::logError("Shared image: its memory could not be %s.",
                   descriptor < 0 ? "exported" : (resource ? "given as pages" : "imported"));
    if (resource) {
      desktop_gpu_resource_destroy(resource);
    }
    desktop_gpu_close(gpu);
    return 1;
  }

  auto rowBytes = shared->rowBytes();
  base::logInfo("Shared image: %dx%d, %u bytes a row, %llu bytes of memory, pages of %llu "
                "bytes mapped with cache mode %u.",
                kSharedWidth, kSharedHeight, rowBytes,
                static_cast<unsigned long long>(shared->memorySize()),
                static_cast<unsigned long long>(size), cache);
  if (size < static_cast<uint64_t>(rowBytes) * kSharedHeight ||
      rowBytes < kSharedWidth * sizeof(uint32_t)) {
    base::logError("Shared image: its pages are smaller than its rows.");
    desktop_gpu_resource_destroy(resource);
    desktop_gpu_close(gpu);
    return 1;
  }

  // What a client does: map the pages and write.
  desktop::base::Pageset pages{desktop::PagesetHandle(handle)};
  auto mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
  auto *base = reinterpret_cast<uint8_t *>(
      mapping.map(pages, size, desktop::MemoryPermissions::kReadWrite,
                  static_cast<desktop::MemoryCache>(cache), 0, mapping.start()));
  auto write = [&](uint32_t (*pattern)(int, int), bool unusedByte = false) {
    for (int y = 0; y < kSharedHeight; ++y) {
      auto *row = reinterpret_cast<uint32_t *>(base + static_cast<size_t>(y) * rowBytes);
      for (int x = 0; x < kSharedWidth; ++x) {
        row[x] = pattern(x, y);
        if (unusedByte) {
          row[x] = (row[x] & 0xffffff) | (static_cast<uint32_t>((x * 17 + y * 43) & 0xff) << 24);
        }
      }
    }
  };

  auto info =
      SkImageInfo::Make(kSharedWidth, kSharedHeight, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  auto surface = SkSurfaces::RenderTarget(recorder.get(), info);
  std::vector<uint32_t> read(static_cast<size_t>(kSharedWidth) * kSharedHeight);
  SkPixmap into(info, read.data(), kSharedWidth * sizeof(uint32_t));
  auto check = [&](const char *when, uint32_t (*pattern)(int, int)) {
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    surface->getCanvas()->drawImage(shared->image(), 0, 0, SkSamplingOptions(), &paint);
    if (!context->readPixels(*recorder, *surface, into)) {
      base::logError("Shared image: reading back the drawing %s failed.", when);
      ++failures;
      return;
    }
    size_t wrong = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kSharedHeight; ++y) {
      for (int x = 0; x < kSharedWidth; ++x) {
        if (read[static_cast<size_t>(y) * kSharedWidth + x] != pattern(x, y)) {
          if (!wrong++) {
            firstX = x;
            firstY = y;
          }
        }
      }
    }
    if (wrong) {
      base::logError("Shared image: drawn %s, %zu pixels differ from what was written, first at "
                     "%d,%d: %08x for %08x.",
                     when, wrong, firstX, firstY,
                     read[static_cast<size_t>(firstY) * kSharedWidth + firstX],
                     pattern(firstX, firstY));
      ++failures;
    }
  };

  if (!surface) {
    base::logError("Shared image: no render target.");
    ++failures;
  } else {
    // Window pixels are BGRX: sampling must ignore the unused byte, including inside a
    // transparent fade target. Test both the initial layout and later host writes.
    write(firstPattern, true);
    check("before its first draw", firstPattern);
    write(secondPattern, true);
    check("after it", secondPattern);

    // The same pixels from a texture Graphite made, in the GPU's own layout and memory.
    SkPixmap source(info.makeAlphaType(kOpaque_SkAlphaType), base, rowBytes);
    auto uploaded = SkImages::TextureFromImage(
        recorder.get(), SkImages::RasterFromPixmapCopy(source), {.fMipmapped = false});
    auto linear = timeSampling(*context, *recorder, *surface, shared->image(), kTimedFrames);
    auto tiled = uploaded ? timeSampling(*context, *recorder, *surface, uploaded, kTimedFrames)
                          : std::vector<uint64_t>{};
    auto spread = [](const std::vector<uint64_t> &times) {
      char text[64];
      if (times.empty()) {
        return std::string("not timed");
      }
      snprintf(text, sizeof(text), "%llu / %llu / %llu us",
               static_cast<unsigned long long>(times.front()),
               static_cast<unsigned long long>(times[times.size() / 2]),
               static_cast<unsigned long long>(times.back()));
      return std::string(text);
    };
    base::logInfo("Shared image: drawing it over a %dx%d surface on the GPU, %d frames after one, "
                  "min / median / max:",
                  kSharedWidth, kSharedHeight, kTimedFrames - 1);
    base::logInfo("  sampled in place, linear in system memory: %s", spread(linear).c_str());
    base::logInfo("  from a texture Graphite made of the same pixels: %s", spread(tiled).c_str());
  }

  // Everything that samples the image finishes before the import goes and the memory is freed.
  surface.reset();
  context->graphite().submit(skgpu::graphite::SyncToCpu::kYes);
  mapping = {};
  pages = {};
  desktop_gpu_resource_destroy(resource);
  desktop_gpu_close(gpu);
  return failures;
}

// Whether a GPU's driver makes images in a layout it names, which another program or the display
// can then be given. Venus's does where the host's does, which Mesa 26.2's RADV does not before
// GFX9.
bool sharesImages() {
  auto *loader = dlopen("libvulkan.so", RTLD_NOW);
  if (!loader) {
    return false;
  }
  auto lookup = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  auto find = [&]<typename Function>(VkInstance instance, Function &function, const char *name) {
    function = reinterpret_cast<Function>(lookup(instance, name));
  };

  PFN_vkCreateInstance createInstance;
  find(nullptr, createInstance, "vkCreateInstance");
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo information{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                   .pApplicationInfo = &application};
  VkInstance instance;
  if (createInstance(&information, nullptr, &instance) != VK_SUCCESS) {
    return false;
  }
  PFN_vkEnumeratePhysicalDevices enumerateDevices;
  PFN_vkEnumerateDeviceExtensionProperties enumerateExtensions;
  PFN_vkDestroyInstance destroyInstance;
  find(instance, enumerateDevices, "vkEnumeratePhysicalDevices");
  find(instance, enumerateExtensions, "vkEnumerateDeviceExtensionProperties");
  find(instance, destroyInstance, "vkDestroyInstance");

  bool shares = false;
  uint32_t count = 0;
  enumerateDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  enumerateDevices(instance, &count, devices.data());
  for (auto device : devices) {
    enumerateExtensions(device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    enumerateExtensions(device, nullptr, &count, extensions.data());
    shares |= std::any_of(extensions.begin(), extensions.end(), [](const auto &extension) {
      return std::string_view(extension.extensionName) ==
             VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
    });
  }
  destroyInstance(instance, nullptr);
  return shares;
}
} // namespace desktop
