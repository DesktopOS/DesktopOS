/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   graphitepresent
 *   Desktop Graphics Utilities
 **********************************************************/
#include <algorithm>
#include <base/process.h>
#include <chrono>
#include <cmath>
#include <drawing/vulkan.h>
#include <stdio.h>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include "include/gpu/graphite/Image.h"

// Takes the screen through drawing::VulkanDisplay and draws a frame shaped like the compositor's
// with Skia Graphite for each of 240 frames: a full-screen gradient, and three moving windows, each
// a shadow, a frame and a title bar around the same GPU-resident image of window contents, scaled.
// It reports how long each part of a frame took, to size a compositor that draws on the GPU.
//
// Exits 0 when every frame was presented, 2 when there is no display to present to, and 1 on any
// failure. See drivers/presentation-proposal.md.
namespace {
using Clock = std::chrono::steady_clock;

constexpr int kNoDisplay = 2;
constexpr int kFrames = 240;

// Window contents: what a client would have drawn, made once on the CPU and uploaded.
constexpr int kContentWidth = 800;
constexpr int kContentHeight = 600;
constexpr float kTitleHeight = 28;

sk_sp<SkImage> makeContents() {
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kContentWidth, kContentHeight));
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorWHITE);

  SkPaint paint;
  paint.setAntiAlias(true);
  for (int row = 0; row < 12; ++row) {
    paint.setColor(row % 2 ? SkColorSetRGB(0xe8, 0xec, 0xf4) : SK_ColorWHITE);
    canvas->drawRect(SkRect::MakeXYWH(0, row * 50.0f, kContentWidth, 50), paint);
    paint.setColor(SkColorSetRGB(0x30, 0x50, 0x90));
    canvas->drawRect(SkRect::MakeXYWH(20, row * 50.0f + 18, 200 + (row * 37) % 300, 14), paint);
  }
  paint.setColor(SkColorSetRGB(0xd0, 0x40, 0x30));
  canvas->drawCircle(640, 150, 90, paint);
  return surface->makeImageSnapshot();
}

// One frame: `frame` moves the windows along their paths.
void drawFrame(SkCanvas &canvas, SkISize size, const SkImage &contents, int frame) {
  SkPoint ends[2] = {{0, 0}, {0, static_cast<float>(size.height())}};
  SkColor4f colors[2] = {SkColor4f::FromColor(SkColorSetRGB(0x20, 0x50, 0x80)),
                         SkColor4f::FromColor(SkColorSetRGB(0x10, 0x20, 0x30))};
  SkPaint background;
  background.setShader(SkShaders::LinearGradient(
      ends, SkGradient(SkGradient::Colors(SkSpan(colors), SkTileMode::kClamp), {})));
  canvas.drawPaint(background);

  SkPaint shadow;
  shadow.setAntiAlias(true);
  shadow.setColor(SkColorSetARGB(0x60, 0, 0, 0));
  SkPaint border;
  border.setAntiAlias(true);
  border.setColor(SkColorSetRGB(0xc0, 0xc4, 0xcc));
  SkPaint title;
  title.setColor(SkColorSetRGB(0x0a, 0x24, 0x6a));

  // Three windows at scales the compositor draws clients at: 1, 1.25 and 0.75.
  const float scales[] = {1.0f, 1.25f, 0.75f};
  for (int window = 0; window < 3; ++window) {
    auto phase = frame * 0.02f + window * 2.1f;
    auto width = kContentWidth * scales[window];
    auto height = kContentHeight * scales[window];
    auto left = (size.width() - width) * (0.5f + 0.45f * std::sin(phase));
    auto top = (size.height() - height - kTitleHeight) * (0.5f + 0.45f * std::cos(phase * 1.3f));
    auto outer =
        SkRect::MakeXYWH(left - 4, top - kTitleHeight - 4, width + 8, height + kTitleHeight + 8);

    canvas.drawRRect(SkRRect::MakeRectXY(outer.makeOffset(8, 8), 6, 6), shadow);
    canvas.drawRRect(SkRRect::MakeRectXY(outer, 6, 6), border);
    canvas.drawRect(SkRect::MakeXYWH(left, top - kTitleHeight, width, kTitleHeight), title);
    canvas.drawImageRect(&contents, SkRect::MakeXYWH(left, top, width, height),
                         SkSamplingOptions(SkFilterMode::kLinear), nullptr);
  }
}

// Microseconds, sorted in place, as "min / median / max".
void report(const char *what, std::vector<long long> &samples) {
  if (samples.empty()) {
    return;
  }
  std::sort(samples.begin(), samples.end());
  printf("  %s: %lld / %lld / %lld us\n", what, samples.front(), samples[samples.size() / 2],
         samples.back());
}

long long since(Clock::time_point from) {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - from).count();
}
} // namespace

int main(int, char *[], char *[]) {
  auto started = Clock::now();
  std::string why;
  auto context =
      desktop::drawing::VulkanContext::create(why, desktop::drawing::VulkanContext::Use::kDisplay);
  if (!context) {
    printf("No Vulkan display: %s.\n", why.c_str());
    return kNoDisplay;
  }

  auto display = desktop::drawing::VulkanDisplay::open(*context, why);
  if (!display) {
    printf("No Vulkan display: %s.\n", why.c_str());
    return kNoDisplay;
  }
  auto size = display->size();
  printf("Display %dx%d on %s, %u images, opened in %lld ms.\n", size.width(), size.height(),
         context->deviceName().c_str(), display->imageCount(), since(started) / 1000);

  auto contents =
      SkImages::TextureFromImage(&display->recorder(), makeContents().get(), {.fMipmapped = false});
  if (!contents) {
    fprintf(stderr, "graphitepresent: uploading the window contents failed\n");
    return 1;
  }

  // Per frame: waiting for an image, recording the drawing, and presenting, which runs the drawing
  // and returns once the image is on the screen; the time from one present's return to the next;
  // and, where the device can time it, how long the drawing took on the GPU, which presenting
  // includes along with waiting for the flip.
  std::vector<long long> acquiring, recording, presenting, intervals, drawing;
  long long first = 0;
  long long firstDrawn = -1;
  uint64_t finished = 0;
  auto last = Clock::now();
  auto begun = last;
  for (int frame = 0; frame < kFrames; ++frame) {
    auto at = Clock::now();
    auto *surface = display->acquire();
    if (!surface) {
      fprintf(stderr, "graphitepresent: acquiring frame %d failed\n", frame);
      return 1;
    }
    auto acquired = since(at);

    at = Clock::now();
    drawFrame(*surface->getCanvas(), size, *contents, frame);
    auto recorded = since(at);

    at = Clock::now();
    if (!display->present()) {
      fprintf(stderr, "graphitepresent: presenting frame %d failed\n", frame);
      return 1;
    }
    auto presented = since(at);

    auto now = Clock::now();
    auto interval = std::chrono::duration_cast<std::chrono::microseconds>(now - last).count();
    last = now;

    // Only a frame whose finish present() has already seen is timed. Any other is skipped, since
    // the time reported would be an earlier frame's.
    long long drawn = -1;
    if (display->timesFrames()) {
      auto frames = display->finishedFrames();
      if (frames.count == finished + 1) {
        drawn = static_cast<long long>(frames.lastGpuNanoseconds / 1000);
      }
      finished = frames.count;
    }

    // The first frame compiles each pipeline, so it is reported on its own.
    if (!frame) {
      first = acquired + recorded + presented;
      firstDrawn = drawn;
      continue;
    }
    if (drawn >= 0) {
      drawing.push_back(drawn);
    }
    acquiring.push_back(acquired);
    recording.push_back(recorded);
    presenting.push_back(presented);
    intervals.push_back(interval);
  }

  auto total = std::chrono::duration_cast<std::chrono::milliseconds>(last - begun).count();
  printf("%d frames presented in %lld ms; the first took %lld us. After it, min / median / max:\n",
         kFrames, static_cast<long long>(total), first);
  report("between presents", intervals);
  report("acquiring", acquiring);
  report("recording", recording);
  report("presenting", presenting);
  if (!display->timesFrames()) {
    printf("  drawing on the GPU: not timed; the device cannot time its work\n");
  } else {
    if (firstDrawn >= 0) {
      printf("  drawing on the GPU, the first frame: %lld us\n", firstDrawn);
    }
    char label[64];
    snprintf(label, sizeof(label), "drawing on the GPU (%zu of %d timed)", drawing.size(),
             kFrames - 1);
    if (drawing.empty()) {
      printf("  %s\n", label);
    } else {
      report(label, drawing);
    }
  }
  return 0;
}
