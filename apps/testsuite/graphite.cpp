#include <base/log.h>
#include <cstdlib>
#include <ctime>
#include <drawing/vulkan.h>
#include <string>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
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

// Fills, an anti-aliased circle and stroke, a gradient and a translucent rotated rectangle: the
// kinds of drawing the UI does, each taking a different Graphite pipeline.
void drawScene(SkCanvas &canvas) {
  canvas.clear(SK_ColorWHITE);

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

  return failures;
}
} // namespace desktop
