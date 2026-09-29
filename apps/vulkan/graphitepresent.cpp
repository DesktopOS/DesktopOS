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
// It reports how long each part of a frame took, to size a compositor that draws on the GPU. Then,
// where the device can time its work, it draws each part of the frame on its own for 60 frames, to
// say how the GPU's time divides among them.
//
// Exits 0 when every frame was presented, 2 when there is no display to present to, and 1 on any
// failure. See drivers/presentation-proposal.md.
namespace {
using Clock = std::chrono::steady_clock;

constexpr int kNoDisplay = 2;
constexpr int kFrames = 240;
constexpr int kPartFrames = 60;

// The parts of a frame. A frame without the gradient is cleared instead.
enum Part : unsigned {
  kGradient = 1,
  kShadows = 2,
  kBorders = 4,
  kTitles = 8,
  kContents = 16,
  kWhole = kGradient | kShadows | kBorders | kTitles | kContents,
};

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

// One frame of the given parts: `frame` moves the windows along their paths.
void drawFrame(SkCanvas &canvas, SkISize size, const SkImage &contents, int frame, unsigned parts) {
  if (!(parts & kGradient)) {
    canvas.clear(SkColorSetRGB(0x10, 0x20, 0x30));
  }
  SkPoint ends[2] = {{0, 0}, {0, static_cast<float>(size.height())}};
  SkColor4f colors[2] = {SkColor4f::FromColor(SkColorSetRGB(0x20, 0x50, 0x80)),
                         SkColor4f::FromColor(SkColorSetRGB(0x10, 0x20, 0x30))};
  SkPaint background;
  background.setShader(SkShaders::LinearGradient(
      ends, SkGradient(SkGradient::Colors(SkSpan(colors), SkTileMode::kClamp), {})));
  if (parts & kGradient) {
    canvas.drawPaint(background);
  }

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

    if (parts & kShadows) {
      canvas.drawRRect(SkRRect::MakeRectXY(outer.makeOffset(8, 8), 6, 6), shadow);
    }
    if (parts & kBorders) {
      canvas.drawRRect(SkRRect::MakeRectXY(outer, 6, 6), border);
    }
    if (parts & kTitles) {
      canvas.drawRect(SkRect::MakeXYWH(left, top - kTitleHeight, width, kTitleHeight), title);
    }
    if (parts & kContents) {
      canvas.drawImageRect(&contents, SkRect::MakeXYWH(left, top, width, height),
                           SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    }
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
// Per frame after the first: waiting for an image, recording the drawing, and presenting, which
// runs the drawing and returns once the image is on the screen; the time from one present's return
// to the next; and, where the device can time it, how long the drawing took on the GPU, which
// presenting includes along with waiting for the flip. The first frame may compile pipelines, so it
// is kept apart.
struct Run {
  std::vector<long long> acquiring, recording, presenting, intervals, drawing;
  long long first = 0;
  long long firstDrawn = -1;
  long long milliseconds = 0;
};

// Presents `frames` frames of `parts`. False, having said why, if one could not be presented.
bool present(desktop::drawing::VulkanDisplay &display, const SkImage &contents, unsigned parts,
             int frames, Run &run) {
  auto size = display.size();
  auto finished = display.finishedFrames().count;
  auto last = Clock::now();
  auto begun = last;
  for (int frame = 0; frame < frames; ++frame) {
    auto at = Clock::now();
    auto *surface = display.acquire();
    if (!surface) {
      fprintf(stderr, "graphitepresent: acquiring frame %d failed\n", frame);
      return false;
    }
    auto acquired = since(at);

    at = Clock::now();
    drawFrame(*surface->getCanvas(), size, contents, frame, parts);
    auto recorded = since(at);

    at = Clock::now();
    if (!display.present()) {
      fprintf(stderr, "graphitepresent: presenting frame %d failed\n", frame);
      return false;
    }
    auto presented = since(at);

    auto now = Clock::now();
    auto interval = std::chrono::duration_cast<std::chrono::microseconds>(now - last).count();
    last = now;

    // Only a frame whose finish present() has already seen is timed. Any other is skipped, since
    // the time reported would be an earlier frame's.
    long long drawn = -1;
    if (display.timesFrames()) {
      auto finishes = display.finishedFrames();
      if (finishes.count == finished + 1) {
        drawn = static_cast<long long>(finishes.lastGpuNanoseconds / 1000);
      }
      finished = finishes.count;
    }

    if (!frame) {
      run.first = acquired + recorded + presented;
      run.firstDrawn = drawn;
      continue;
    }
    if (drawn >= 0) {
      run.drawing.push_back(drawn);
    }
    run.acquiring.push_back(acquired);
    run.recording.push_back(recorded);
    run.presenting.push_back(presented);
    run.intervals.push_back(interval);
  }
  run.milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(last - begun).count();
  return true;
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

  Run whole;
  if (!present(*display, *contents, kWhole, kFrames, whole)) {
    return 1;
  }

  printf("%d frames presented in %lld ms; the first took %lld us. After it, min / median / max:\n",
         kFrames, whole.milliseconds, whole.first);
  report("between presents", whole.intervals);
  report("acquiring", whole.acquiring);
  report("recording", whole.recording);
  report("presenting", whole.presenting);
  if (!display->timesFrames()) {
    printf("  drawing on the GPU: not timed; the device cannot time its work\n");
    return 0;
  }
  if (whole.firstDrawn >= 0) {
    printf("  drawing on the GPU, the first frame: %lld us\n", whole.firstDrawn);
  }
  char label[64];
  snprintf(label, sizeof(label), "drawing on the GPU (%zu of %d timed)", whole.drawing.size(),
           kFrames - 1);
  if (whole.drawing.empty()) {
    printf("  %s\n", label);
  } else {
    report(label, whole.drawing);
  }

  // Each part on its own: every one but the gradient over a cleared screen, and the whole frame
  // again last, to show whether the GPU's speed changed over the run.
  struct {
    const char *name;
    unsigned parts;
  } const alone[] = {
      {"clearing the screen", 0},  {"the gradient", kGradient}, {"shadows", kShadows},
      {"borders", kBorders},       {"title bars", kTitles},     {"window contents", kContents},
      {"the whole frame", kWhole},
  };
  printf(
      "Drawing on the GPU by part, alone over a cleared screen but for the gradient, each for %d "
      "frames after one, min / median / max:\n",
      kPartFrames - 1);
  for (const auto &part : alone) {
    Run run;
    if (!present(*display, *contents, part.parts, kPartFrames, run)) {
      return 1;
    }
    snprintf(label, sizeof(label), "%s (%zu timed)", part.name, run.drawing.size());
    if (run.drawing.empty()) {
      printf("  %s\n", label);
    } else {
      report(label, run.drawing);
    }
  }
  return 0;
}
